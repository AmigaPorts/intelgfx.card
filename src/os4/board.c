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

static unsigned pixelBytes(const struct BoardInfo* board, RGBFTYPE format)
{
    switch (format) {
        case RGBFB_CLUT:
            return (board->RGBFormats & RGBFF_CLUT) ? 1 : 0;
        case RGBFB_R5G6B5PC:
            return 2;
        case RGBFB_B8G8R8A8:
            return 4;
        default:
            return 0;
    }
}

static UWORD calculatePitch(struct BoardInfo* board, UWORD width, RGBFTYPE format)
{
    unsigned bytes = pixelBytes(board, format);
    ULONG pitch = ((ULONG)width * bytes + 63) & ~63UL;
    return bytes && pitch <= 65472 ? pitch : 0;
}

static APTR calculateMemory(struct BoardInfo* board, APTR memory, RGBFTYPE format)
{
    return pixelBytes(board, format) ? memory : NULL;
}

static ULONG compatibleFormats(struct BoardInfo* board, RGBFTYPE format)
{
    return pixelBytes(board, format) ? board->RGBFormats : 0;
}

static void show(struct IntelBoard* card)
{
    if (card->selected && card->visible && card->panned && card->info->ModeInfo &&
        card->info->Depth == card->bytes * 8) {
        struct ModeInfo* mode = card->info->ModeInfo;
        programIntelScanout(&card->hardware, &card->scanout, card->offset, card->pitch,
            mode->Width, mode->Height, card->bytes, (const UBYTE*)card->info->CLUT);
    }
}

static void setGeometry(struct BoardInfo* board, struct ModeInfo* mode, BOOL border)
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    struct IntelPanelTiming* panel = &card->scanout.panel;
    if (!mode || mode->Width != panel->width || mode->Height != panel->height ||
        (mode->Depth != 16 && mode->Depth != 32 && !(mode->Depth == 8 && card->scanout.indexed_supported))) {
        return;
    }
    if (board->Depth != mode->Depth) {
        card->panned = FALSE;
    }
    board->ModeInfo = mode;
    board->Border = border;
    board->Depth = mode->Depth;
}

static void setPanning(struct BoardInfo* board, UBYTE* memory, UWORD width,
    WORD x, WORD y, RGBFTYPE format)
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    unsigned bytes = pixelBytes(board, format);
    ULONG pitch = calculatePitch(board, width, format);
    if (!bytes || !pitch || x < 0 || y < 0 || (ULONG)memory < (ULONG)board->MemoryBase ||
        (ULONG)x + card->scanout.panel.width > width) {
        return;
    }

    uint64_t offset = (ULONG)memory - (ULONG)board->MemoryBase + (uint64_t)(UWORD)y * pitch + (ULONG)x * bytes;
    uint64_t end = offset + (uint64_t)(card->scanout.panel.height - 1) * pitch +
        (ULONG)card->scanout.panel.width * bytes;
    if (end > board->MemorySize || offset % bytes) {
        return;
    }
    card->pitch = pitch;
    card->offset = offset;
    card->bytes = bytes;
    card->panned = TRUE;
    board->XOffset = x;
    board->YOffset = y;
    board->RGBFormat = format;
    show(card);
}

static BOOL setDisplay(struct BoardInfo* board, BOOL enabled)
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    card->visible = enabled;
    if (enabled) {
        show(card);
    } else {
        blankIntelScanout(&card->hardware, &card->scanout, TRUE);
    }
    return TRUE;
}

static BOOL setSwitch(struct BoardInfo* board, BOOL enabled)
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    BOOL previous = board->MoniSwitch;
    board->MoniSwitch = !!enabled;
    card->selected = !!enabled;
    if (enabled) {
        show(card);
    } else {
        restoreIntelScanout(&card->hardware, &card->scanout);
    }
    return previous;
}

static void setDAC(struct BoardInfo* board, RGBFTYPE format)
{
    if (pixelBytes(board, format)) {
        board->RGBFormat = format;
    }
}

static void setColors(struct BoardInfo* board, UWORD first, UWORD count)
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    if (board->RGBFormat == RGBFB_CLUT) {
        setIntelPalette(&card->hardware, &card->scanout, first, count, (const UBYTE*)board->CLUT);
    }
}

static LONG resolveClock(struct BoardInfo* board, struct ModeInfo* mode, ULONG requested,
    RGBFTYPE format)
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    if (!mode || !requested || !pixelBytes(board, format)) {
        return -1;
    }
    mode->PixelClock = card->scanout.panel.pixel_clock_hz;
    return 0;
}

static ULONG getClock(struct BoardInfo* board, struct ModeInfo* mode, ULONG index,
    RGBFTYPE format)
{
    (void)mode;
    struct IntelBoard* card = (APTR)board->CardData[0];
    return index == 0 && pixelBytes(board, format) ? card->scanout.panel.pixel_clock_hz : 0;
}

static void setClock(struct BoardInfo* board)
{
    /* The one eDP timing uses the active link clock. */
    (void)board;
}

static void setMemoryMode(struct BoardInfo* board, RGBFTYPE format)
{
    /* All supported formats share the linear GGTT aperture. */
    (void)board;
    (void)format;
}

static BOOL syncState(struct BoardInfo* board, BOOL expected)
{
    (void)expected;
    struct IntelBoard* card = (APTR)board->CardData[0];
    return intelVerticalBlank(&card->hardware, &card->scanout.panel);
}

static void waitSync(struct BoardInfo* board, BOOL end)
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    for (unsigned i = 0; i < 65536 && intelVerticalBlank(&card->hardware, &card->scanout.panel) == !!end; ++i) {
    }
}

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

    for (unsigned i = 0; i < MODE_COUNT; ++i) {
        const BOOL supported = (i == CHUNKY && indexed) || i == HI_COLOR || i == TRUE_ALPHA;
        board->MaxHorValue[i] = supported ? panel->htotal : 0;
        board->MaxVerValue[i] = supported ? panel->vtotal : 0;
        board->MaxHorResolution[i] = supported ? panel->width : 0;
        board->MaxVerResolution[i] = supported ? panel->height : 0;
        board->PixelClockCount[i] = supported ? 1 : 0;
        if (supported) {
            struct ModeInfo* mode = i == CHUNKY ? indexed : i == HI_COLOR ? &card->rgb565 : &card->xrgb;
            mode->Width = panel->width;
            mode->Height = panel->height;
            mode->Depth = i == CHUNKY ? 8 : i == HI_COLOR ? 16 : 32;
            mode->PixelClock = panel->pixel_clock_hz;
            mode->HorTotal = panel->htotal;
            mode->VerTotal = panel->vtotal;
            mode->HorSyncStart = panel->hsync_start - panel->width;
            mode->VerSyncStart = panel->vsync_start - panel->height;
            mode->HorSyncSize = panel->hsync_end - panel->hsync_start;
            mode->VerSyncSize = panel->vsync_end - panel->vsync_start;
            mode->Flags = (panel->hsync_positive ? GMF_HPOLARITY : 0) | (panel->vsync_positive ? GMF_VPOLARITY : 0);
            resolution->Modes[i] = mode;
        }
    }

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
