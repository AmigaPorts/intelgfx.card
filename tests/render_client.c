/* SPDX-License-Identifier: MPL-2.0 */
#include "render_fixture.h"
#include <intelgfx/program.h>
#include <graphics/gfx.h>
#include <inline/macros.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Library* P96Base;

int main(int argc, char** argv)
{
    BOOL recover = argc == 2 && !strcmp(argv[1], "RELEASE");
    BOOL blit = argc == 2 && !strcmp(argv[1], "BLIT");
    BOOL swap_rg = argc == 3 && !strcmp(argv[1], "PROGRAMSWAP");
    BOOL uniforms = argc == 3 && !strcmp(argv[1], "UNIFORMS");
    BOOL dynamic = uniforms || swap_rg || (argc == 3 && !strcmp(argv[1], "PROGRAM"));
    if (argc != 1 && !recover && !blit && !dynamic) {
        puts("IntelRcsDraw [BLIT|RELEASE|PROGRAM file|PROGRAMSWAP file|UNIFORMS file]");
        return 20;
    }

    /* Only use the test Resident already registered with Exec by the test
     * monitor. Looking up the production card or loading a second module
     * cannot grant another client the active PCI claim. */
    Forbid();
    struct Library* probe = FindName(&SysBase->LibList, INTEL_FIXTURE_NAME) ?
        OpenLibrary(INTEL_FIXTURE_NAME, 1) : NULL;
    Permit();
    if (!probe) {
        puts("The IntelRcsProbe.card test monitor is absent. No GPU operation was requested.");
        return 5;
    }
    int rc = 20;
    struct Screen* screen = NULL;
    APTR front = NULL;
    uint8_t* bundle = NULL;
    ULONG length = 0;
    if (probe->lib_NegSize < 42) {
        goto finished;
    }
    struct Task* task = FindTask(NULL);
    if ((uintptr_t)&screen <= (uintptr_t)task->tc_SPLower ||
        (uintptr_t)&screen - (uintptr_t)task->tc_SPLower < 16384) {
        puts("Use Stack 32768 before running IntelRcsDraw.");
        goto finished;
    }

    if (!recover) {
        P96Base = OpenLibrary("Picasso96API.library", 2);
        if (!P96Base || !(screen = LockPubScreen(NULL))) {
            goto finished;
        }
        front = (APTR)p96GetBitMapAttr(screen->RastPort.BitMap, P96BMA_MEMORY);
        if (!front) {
            puts("The default public screen has no P96 display memory.");
            rc = 5;
            goto finished;
        }
    }

    if (dynamic) {
        FILE* file = fopen(argv[2], "rb");
        if (!file) {
            puts("Could not open linked Intel program.");
            goto finished;
        }

        bundle = malloc(INTEL_PROGRAM_LIMIT + 1);
        length = bundle ? fread(bundle, 1, INTEL_PROGRAM_LIMIT + 1, file) : 0;
        bool valid = !ferror(file) && length >= INTEL_PROGRAM_HEADER && length <= INTEL_PROGRAM_LIMIT;
        fclose(file);
        if (!valid) {
            puts("Invalid linked Intel program length.");
            goto finished;
        }
    }

    struct IntelFixtureReport report = {.id = blit ? INTEL_BCS_FIXTURE_ID : INTEL_FIXTURE_ID};
    ULONG request = recover ? INTEL_TEST_RELEASE : blit ? INTEL_TEST_BLIT :
        uniforms ? INTEL_TEST_UNIFORM_SPLIT : swap_rg ? INTEL_TEST_SWAPPED_PROGRAM : dynamic ? INTEL_TEST_PROGRAM : INTEL_TEST_DRAW;
    LP5NR(0x2a, RunIntelFixture, struct IntelFixtureReport*, &report, a0, APTR, front, a1,
        ULONG, request, d0, const uint8_t*, bundle, a2, ULONG, length, d1, , probe);
    static const char* const stages[] = {"test board absent", "busy", "scanout/PCI ownership",
        "P96 allocation", "MI copy", "RCS queue", "cache policy", "initial context", "blue fill",
        "red triangle", "completed", "released", "RGB565PC fills", "BGRA8 fills", "BCS queue",
        "direct rectangle copy", "overlapping rectangle copy", "invalid linked program"};
    const char* stage = report.step < sizeof(stages)/sizeof(*stages) ? stages[report.step] : "invalid result";
    printf("%s. Fence %lu, MOCS %lu, %lu words checked, %lu mismatches, red %lu, blue %lu, edge %lu.\n",
        stage, (ULONG)report.sequence, (ULONG)report.mocs, (ULONG)report.checked, (ULONG)report.wrong,
        (ULONG)report.red, (ULONG)report.blue, (ULONG)report.edge);
    if (report.retained) {
        puts("GPU retirement is pending. The test card retains its private memory. Retry IntelRcsDraw RELEASE.");
    } else if (report.step == INTEL_FIXTURE_COMPLETE || report.step == INTEL_FIXTURE_RELEASED) {
        rc = 0;
    } else if (report.step == INTEL_FIXTURE_ABSENT || report.step == INTEL_FIXTURE_BUSY) {
        rc = 5;
    }

finished:
    free(bundle);
    if (screen) {
        UnlockPubScreen(NULL, screen);
    }
    if (P96Base) {
        CloseLibrary(P96Base);
    }
    CloseLibrary(probe);
    return rc;
}
