/* SPDX-License-Identifier: MPL-2.0 */
// OS4 RTG flags from AmigaPorts/virtiogfx.card acce4d1, src/os4/board.c (MPL-2.0).
// The callbacks follow the Intel 68k card in ../main.c with the PPC RTG ABI.
#include "os4/board.h"

#include <interfaces/exec.h>

enum {
    BT_Prototype7 = 23,
    BIF_INTERNALMODESONLY = 1 << 11,
    BIF_HIRESSPRITE = 1 << 16,
    BIF_INDISPLAYCHAIN = 1 << 20,
    BIF_SYSTEM2SCREENBLITS = 1 << 25,
    BIF_GRANTDIRECTACCESS = 1 << 26,
    BIF_PALETTESWITCH = 1 << 27,
    BIF_DACSWITCH = 1 << 28
};

enum { P96F_PUBLIC = 2, GMF_HPOLARITY = 8, GMF_VPOLARITY = 16 };

static const char board_name[] = INTEL_BOARD_NAME;

_Static_assert(sizeof(board_name) + sizeof("65535-P96Mode") - 1 <= sizeof(((struct LibResolution*)0)->Name),
    "Picasso96 preview name must fit the resolution record");

#include "panel.h"

bool initIntelBoard(struct IntelBoard* card, struct Library* library, ULONG display_id)
{
    struct BoardInfo* board = card->info;
    if (!board || card->initialized || board->CardData[0] || board->BoardNum > 9 || display_id == UINT32_MAX ||
        board->ResolutionsList.mlh_Head != (APTR)&board->ResolutionsList.mlh_Tail) {
        return false;
    }

    struct ExecIFace* exec = (struct ExecIFace*)card->hardware.exec->MainInterface;
    struct LibResolution* resolution = &card->resolution;
    struct ModeInfo* indexed = card->scanout.indexed_supported ? &card->indexed : NULL;

    board->CardBase = library;
    board->ExecBase = card->hardware.exec;
    board->BoardName = (APTR)board_name;
    board->BoardType = BT_Prototype7;
    board->GraphicsControllerType = 0;
    board->PaletteChipType = 0;
    board->BitsPerCannon = 8;
    board->Flags &= ~(0xffffUL | BIF_HIRESSPRITE | BIF_SYSTEM2SCREENBLITS | BIF_PALETTESWITCH | BIF_DACSWITCH);
    board->Flags |= BIF_INTERNALMODESONLY | BIF_INDISPLAYCHAIN | BIF_GRANTDIRECTACCESS;
    board->RGBFormats = RGBFF_R5G6B5PC | RGBFF_B8G8R8A8;
    if (indexed) {
        board->RGBFormats |= RGBFF_CLUT;
    }
    board->SoftSpriteFlags = board->RGBFormats;
    board->CardData[0] = (ULONG)card;
    board->SetSwitch = setSwitch;
    board->SetMemoryMode = setMemoryMode;
    board->SetColorArray = setColors;
    board->SetDAC = setDAC;
    board->SetGC = setGeometry;
    board->SetPanning = setPanning;
    board->CalculateBytesPerRow = calculatePitch;
    board->CalculateMemory = calculateMemory;
    board->GetCompatibleFormats = compatibleFormats;
    board->SetDisplay = setDisplay;
    board->ResolvePixelClock = resolveClock;
    board->GetPixelClock = getClock;
    board->SetClock = setClock;
    board->WaitVerticalSync = waitSync;
    board->GetVSyncState = syncState;

    const struct IntelPanelTiming* panel = &card->scanout.panel;
    exec->CopyMem("P96-0:", resolution->P96ID, sizeof(resolution->P96ID));
    resolution->P96ID[4] += board->BoardNum;
    resolution->Node.ln_Name = resolution->P96ID;
    exec->CopyMem((APTR)board_name, resolution->Name, sizeof(board_name));
    resolution->DisplayID = display_id;
    resolution->Width = panel->width;
    resolution->Height = panel->height;
    resolution->Flags = P96F_PUBLIC;
    resolution->BoardInfo = board;

    setPanelModes(board, resolution, panel, indexed, &card->rgb565, &card->xrgb);

    exec->AddTail((struct List*)&board->ResolutionsList, &resolution->Node);
    card->visible = TRUE;
    card->initialized = true;
    if (!(board->Flags & BIF_NOBLITTER)) {
        installIntelBlitter(&card->blitter, &card->hardware, &card->scanout, board);
        if (!(board->Flags & BIF_BLITTER)) {
            board->Flags |= BIF_NOBLITTER;
        }
    }
    return true;
}
