/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

// The two RTG ABIs use the same panel and scanout operations.
#ifdef __amigaos4__
#define PANEL_REG(name)
#else
#define PANEL_REG(name) asm(name)
#endif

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

static UWORD panelPitch(struct BoardInfo* board, UWORD width, RGBFTYPE format)
{
    unsigned bytes = pixelBytes(board, format);
    ULONG pitch = ((ULONG)width * bytes + 63) & ~63UL;
    return bytes && pitch <= 65472 ? pitch : 0;
}

#ifdef __amigaos4__
static UWORD calculatePitch(struct BoardInfo* board, UWORD width, RGBFTYPE format)
{
    return panelPitch(board, width, format);
}

static APTR calculateMemory(struct BoardInfo* board, APTR memory, RGBFTYPE format)
{
    return pixelBytes(board, format) ? memory : NULL;
}

#else
static UWORD calculatePitch(struct BoardInfo* board PANEL_REG("a0"), UWORD width PANEL_REG("d0"), UWORD height PANEL_REG("d1"),
    struct ModeInfo* mode PANEL_REG("a1"), RGBFTYPE format PANEL_REG("d7"))
{
    (void)height;
    (void)mode;
    return panelPitch(board, width, format);
}

static APTR calculateMemory(struct BoardInfo* board PANEL_REG("a0"), APTR memory PANEL_REG("a1"),
    struct RenderInfo* render PANEL_REG("d0"), RGBFTYPE format PANEL_REG("d7"))
{
    (void)render;
    return pixelBytes(board, format) ? memory : NULL;
}

// The newer Picasso96 callback passes an additional word in D1.
static APTR calculateMemoryWithD1(struct BoardInfo* board PANEL_REG("a0"), APTR memory PANEL_REG("a1"),
    struct RenderInfo* render PANEL_REG("d0"), UWORD extra PANEL_REG("d1"), RGBFTYPE format PANEL_REG("d7"))
{
    (void)extra;
    return calculateMemory(board, memory, render, format);
}

#endif

static ULONG compatibleFormats(struct BoardInfo* board PANEL_REG("a0"), RGBFTYPE format PANEL_REG("d7"))
{
    return pixelBytes(board, format) ? board->RGBFormats : 0;
}

static void show(struct IntelBoard* card)
{
    if (card->selected && card->visible && card->panned && card->info->ModeInfo) {
#ifdef __amigaos4__
        if (card->info->Depth != card->bytes * 8) {
            return;
        }
#endif
        struct ModeInfo* mode = card->info->ModeInfo;
        programIntelScanout(&card->hardware, &card->scanout, card->offset, card->pitch,
            mode->Width, mode->Height, card->bytes, (const UBYTE*)card->info->CLUT);
    }
}

static void setGeometry(struct BoardInfo* board PANEL_REG("a0"), struct ModeInfo* mode PANEL_REG("a1"), BOOL border PANEL_REG("d0"))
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

#ifdef __amigaos4__
static void setPanning(struct BoardInfo* board, UBYTE* memory, UWORD width, WORD x, WORD y, RGBFTYPE format)
{
#else
static void setPanning(struct BoardInfo* board PANEL_REG("a0"), UBYTE* memory PANEL_REG("a1"), UWORD width PANEL_REG("d0"),
    UWORD height PANEL_REG("d3"), WORD x PANEL_REG("d1"), WORD y PANEL_REG("d2"), RGBFTYPE format PANEL_REG("d7"))
{
    (void)height; /* rtg.library 40 passes the virtual width only. */
#endif
    struct IntelBoard* card = (APTR)board->CardData[0];
    unsigned bytes = pixelBytes(board, format);
    ULONG pitch = panelPitch(board, width, format);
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

static BOOL setDisplay(struct BoardInfo* board PANEL_REG("a0"), BOOL enabled PANEL_REG("d0"))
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

static BOOL setSwitch(struct BoardInfo* board PANEL_REG("a0"), BOOL enabled PANEL_REG("d0"))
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

#ifdef __amigaos4__
static void setDAC(struct BoardInfo* board, RGBFTYPE format)
{
#else
static void setDAC(struct BoardInfo* board PANEL_REG("a0"), UWORD region PANEL_REG("d0"), RGBFTYPE format PANEL_REG("d7"))
{
    (void)region;
#endif
    if (pixelBytes(board, format)) {
        board->RGBFormat = format;
    }
}

static void setColors(struct BoardInfo* board PANEL_REG("a0"), UWORD first PANEL_REG("d0"), UWORD count PANEL_REG("d1"))
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    if (board->RGBFormat == RGBFB_CLUT) {
        setIntelPalette(&card->hardware, &card->scanout, first, count, (const UBYTE*)board->CLUT);
    }
}

static LONG resolveClock(struct BoardInfo* board PANEL_REG("a0"), struct ModeInfo* mode PANEL_REG("a1"), ULONG requested PANEL_REG("d0"),
    RGBFTYPE format PANEL_REG("d7"))
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    if (!mode || !requested || !pixelBytes(board, format)) {
        return -1;
    }
    mode->PixelClock = card->scanout.panel.pixel_clock_hz;
    return 0;
}

static ULONG getClock(struct BoardInfo* board PANEL_REG("a0"), struct ModeInfo* mode PANEL_REG("a1"), ULONG index PANEL_REG("d0"),
    RGBFTYPE format PANEL_REG("d7"))
{
    (void)mode;
    struct IntelBoard* card = (APTR)board->CardData[0];
    return index == 0 && pixelBytes(board, format) ? card->scanout.panel.pixel_clock_hz : 0;
}

static void setClock(struct BoardInfo* board PANEL_REG("a0"))
{
    /* The one eDP timing uses the active link clock. */
    (void)board;
}

static void setMemoryMode(struct BoardInfo* board PANEL_REG("a0"), RGBFTYPE format PANEL_REG("d7"))
{
    /* All supported formats share the linear GGTT aperture. */
    (void)board;
    (void)format;
}

static BOOL syncState(struct BoardInfo* board PANEL_REG("a0"), BOOL expected PANEL_REG("d0"))
{
    (void)expected;
    struct IntelBoard* card = (APTR)board->CardData[0];
    return intelVerticalBlank(&card->hardware, &card->scanout.panel);
}

static void waitSync(struct BoardInfo* board PANEL_REG("a0"), BOOL end PANEL_REG("d0"))
{
    struct IntelBoard* card = (APTR)board->CardData[0];
    for (unsigned i = 0; i < 65536 && intelVerticalBlank(&card->hardware, &card->scanout.panel) == !!end; ++i) {
    }
}

#undef PANEL_REG

static void setPanelModes(struct BoardInfo* board, struct LibResolution* resolution,
    const struct IntelPanelTiming* panel, struct ModeInfo* indexed, struct ModeInfo* rgb565, struct ModeInfo* xrgb)
{
    for (unsigned i = 0; i < MAXMODES; ++i) {
        const BOOL supported = (i == CHUNKY && indexed) || i == HICOLOR || i == TRUEALPHA;
        board->MaxHorValue[i] = supported ? panel->htotal : 0;
        board->MaxVerValue[i] = supported ? panel->vtotal : 0;
        board->MaxHorResolution[i] = supported ? panel->width : 0;
        board->MaxVerResolution[i] = supported ? panel->height : 0;
        board->PixelClockCount[i] = supported ? 1 : 0;
        if (supported) {
            struct ModeInfo* mode = i == CHUNKY ? indexed : i == HICOLOR ? rgb565 : xrgb;
            mode->Width = panel->width;
            mode->Height = panel->height;
            mode->Depth = i == CHUNKY ? 8 : i == HICOLOR ? 16 : 32;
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
}
