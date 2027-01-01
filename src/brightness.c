/* SPDX-License-Identifier: MPL-2.0 */
#include <proto/exec.h>
#include <proto/intelgfx.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

struct Library* IntelGfxBase;
struct Library* P96Base;

static LONG stepBrightness(APTR memory, LONG delta)
{
    LONG current = IntelPanelBrightness(memory, 0);
    if (current < 1 || current > 100) {
        return -1;
    }

    LONG target = current + delta;
    if (target < 1) {
        target = 1;
    } else if (target > 100) {
        target = 100;
    }

    return target == current ? current : IntelPanelBrightness(memory, target);
}

int main(int argc, char** argv)
{
    LONG percent = 0;
    LONG direction = 0;

    if (argc > 1) {
        if (!strcasecmp(argv[1], "UP")) {
            direction = 1;
        } else if (!strcasecmp(argv[1], "DOWN")) {
            direction = -1;
        }

        int value = direction ? 2 : 1;
        if (argc == value) {
            percent = 5;
        } else if (argc == value + 1) {
            char* end;
            percent = strtol(argv[value], &end, 10);
            if (*end) {
                percent = 0;
            }
        }

        if (percent < 1 || percent > 100) {
            puts("Usage: IntelBrightness [1-100 | UP [1-100] | DOWN [1-100]]");
            return 10;
        }
    }

    LONG result = -1;
    IntelGfxBase = OpenLibrary("intelgfx.card", 1);
    P96Base = OpenLibrary("Picasso96API.library", 2);
    if (IntelGfxBase && IntelGfxBase->lib_NegSize >= 54 &&
        (IntelGfxBase->lib_Version > 1 || IntelGfxBase->lib_Revision >= 2) && P96Base) {
        struct Screen* screen = LockPubScreen(NULL);
        if (screen) {
            APTR memory = (APTR)p96GetBitMapAttr(screen->RastPort.BitMap, P96BMA_BOARDMEMBASE);
            if (memory) {
                result = direction ? stepBrightness(memory, direction * percent) : IntelPanelBrightness(memory, percent);
            }
            UnlockPubScreen(NULL, screen);
        }
    }

    if (P96Base) {
        CloseLibrary(P96Base);
    }
    if (IntelGfxBase) {
        CloseLibrary(IntelGfxBase);
    }
    if (result < 0) {
        puts("No active Intel panel with brightness control. Requires intelgfx.card 1.2 or later.");
        return 20;
    }

    printf("Panel brightness %ld%%\n", result);
    return 0;
}
