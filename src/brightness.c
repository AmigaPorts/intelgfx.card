/* SPDX-License-Identifier: MPL-2.0 */
#include <proto/exec.h>
#include <proto/intelgfx.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <stdio.h>
#include <stdlib.h>

struct Library* IntelGfxBase;
struct Library* P96Base;

int main(int argc, char** argv)
{
    LONG percent = 0;
    if (argc > 1) {
        char* end;
        percent = strtol(argv[1], &end, 10);
        if (argc != 2 || *end || percent < 1 || percent > 100) {
            puts("Usage: IntelBrightness [1-100]");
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
                result = IntelPanelBrightness(memory, percent);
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
