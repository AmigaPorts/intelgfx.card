/* SPDX-License-Identifier: MPL-2.0 */
// Intel UHD 620 eDP Picasso96 driver. Library organization follows VideoCore.card
// by Michal Schulz (MPL-2.0); all hardware access is through public pcie.library.
#include "scanout.h"
#include "blitter.h"
#ifdef INTEL_FIXTURE
#include "render_fixture.h"
#else
#include "programmable.h"
#ifdef INTEL_RTG3D_TRIAL
#include "rtg3d_trial.h"
#endif
#endif

#include <stdint.h>
#include <exec/memory.h>
#include <exec/resident.h>
#include <boardinfo.h>

#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/dos.h>
#include <graphics/displayinfo.h>
#include <graphics/gfxbase.h>
#include <proto/graphics.h>
#include <proto/pcie.h>

LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
    return -1;
}

extern const char rom_end;
static const char device_name[] = LIBRARY_NAME;
static const char device_id[] = VERSION_STRING;
static const char board_name[] = INTEL_BOARD_NAME;

// rtg.library 40 appends the decimal board number and "-P96Mode" to this name.
_Static_assert(sizeof(board_name) + sizeof("65535-P96Mode") - 1 <= sizeof(((struct LibResolution*)0)->Name),
    "Picasso96 preview name must fit the resolution record");
static const ULONG init_table[];

struct IntelCard {
    struct Node node;
    struct IntelGraphics hardware;
    struct IntelScanout scanout;
    struct IntelBlitter blitter;
    struct BoardInfo* board;
    ULONG offset;
    UWORD pitch, bytes;
    BOOL initialized, selected, visible, panned;
#ifdef INTEL_FIXTURE
    struct IntelFixture* pending_test;
#else
    struct Intel3DDevice* render;
#ifdef INTEL_RTG3D_TRIAL
    struct IntelRTGTrialProvider trial;
#endif
#endif
};

struct IntelBase {
    struct CardBase card;
    struct List boards;
};

const struct Resident cardResident __attribute__((used, aligned(2))) = {RTC_MATCHWORD, (struct Resident*)&cardResident,
    (APTR)&rom_end, RTF_AUTOINIT, LIBRARY_VERSION, NT_LIBRARY, 0, (APTR)device_name, (APTR)device_id, (APTR)init_table};

static struct IntelCard* findInstance(struct IntelBase* base, struct BoardInfo* board)
{
    for (struct Node* node = base->boards.lh_Head; node->ln_Succ; node = node->ln_Succ) {
        struct IntelCard* card = (APTR)node;

        if (card->board == board) {
            return card;
        }
    }
    return NULL;
}

static BOOL findCard(struct BoardInfo* board asm("a0"), struct IntelBase* base asm("a6"))
{
    struct ExecBase* SysBase = base->card.ExecBase;
    if (!board || findInstance(base, board)) {
        return FALSE;
    }

    struct Library* PCIEBase = OpenLibrary("pcie.library", 2);
    if (!PCIEBase) {
        PCIEBase = OpenLibrary("bcmpcie.library", 2);
    }

    if (!PCIEBase) {
        return FALSE;
    }
    struct IntelCard* card = AllocMem(sizeof(*card), MEMF_PUBLIC | MEMF_CLEAR);
    if (card) {
        struct pci_dev* device = NULL;
        while ((device = pci_find_device(0x8086, 0x5917, device))) {
            if (!openIntelGraphics(&card->hardware, SysBase, PCIEBase, device)) {
                continue;
            }

            if (acquireIntelScanout(&card->hardware, &card->scanout)) {
                card->board = board;
                board->MemoryBase = card->scanout.memory;
                board->MemorySize = card->scanout.memory_size;
                board->MemorySpaceBase = board->MemoryBase;
                board->MemorySpaceSize = board->MemorySize;
                AddTail(&base->boards, &card->node);
                return TRUE;
            }
            closeIntelGraphics(&card->hardware);
        }
        FreeMem(card, sizeof(*card));
    }
    CloseLibrary(PCIEBase);
    return FALSE;
}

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

static UWORD calculatePitch(struct BoardInfo* board asm("a0"), UWORD width asm("d0"), UWORD height asm("d1"),
    struct ModeInfo* mode asm("a1"), RGBFTYPE format asm("d7"))
{
    (void)height;
    (void)mode;
    unsigned bytes = pixelBytes(board, format);
    ULONG pitch = ((ULONG)width * bytes + 63) & ~63UL;
    return bytes && pitch <= 65472 ? pitch : 0;
}

static APTR calculateMemory(struct BoardInfo* board asm("a0"), APTR memory asm("a1"),
    struct RenderInfo* render asm("d0"), RGBFTYPE format asm("d7"))
{
    (void)render;
    return pixelBytes(board, format) ? memory : NULL;
}

// The newer Picasso96 callback passes an additional word in D1.
static APTR calculateMemoryWithD1(struct BoardInfo* board asm("a0"), APTR memory asm("a1"),
    struct RenderInfo* render asm("d0"), UWORD extra asm("d1"), RGBFTYPE format asm("d7"))
{
    (void)extra;
    return calculateMemory(board, memory, render, format);
}

static ULONG compatibleFormats(struct BoardInfo* board asm("a0"), RGBFTYPE format asm("d7"))
{
    return pixelBytes(board, format) ? board->RGBFormats : 0;
}

static void show(struct IntelCard* card)
{
    if (card->selected && card->visible && card->panned && card->board->ModeInfo) {
        struct ModeInfo* mode = card->board->ModeInfo;
        programIntelScanout(&card->hardware, &card->scanout, card->offset, card->pitch,
            mode->Width, mode->Height, card->bytes, (const UBYTE*)card->board->CLUT);
    }
}

static void setGeometry(struct BoardInfo* board asm("a0"), struct ModeInfo* mode asm("a1"), BOOL border asm("d0"))
{
    struct IntelCard* card = (APTR)board->CardData[0];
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

static void setPanning(struct BoardInfo* board asm("a0"), UBYTE* memory asm("a1"), UWORD width asm("d0"),
    UWORD height asm("d3"), WORD x asm("d1"), WORD y asm("d2"), RGBFTYPE format asm("d7"))
{
    (void)height; /* rtg.library 40 passes the virtual width only. */
    struct IntelCard* card = (APTR)board->CardData[0];
    unsigned bytes = pixelBytes(board, format);
    ULONG pitch = calculatePitch(board, width, 0, NULL, format);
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

static BOOL setDisplay(struct BoardInfo* board asm("a0"), BOOL enabled asm("d0"))
{
    struct IntelCard* card = (APTR)board->CardData[0];
    card->visible = enabled;
    if (enabled) {
        show(card);
    } else {
        blankIntelScanout(&card->hardware, &card->scanout, TRUE);
    }
    return TRUE;
}

static BOOL setSwitch(struct BoardInfo* board asm("a0"), BOOL enabled asm("d0"))
{
    struct IntelCard* card = (APTR)board->CardData[0];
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

static void setDAC(struct BoardInfo* board asm("a0"), UWORD region asm("d0"), RGBFTYPE format asm("d7"))
{
    (void)region;
    if (pixelBytes(board, format)) {
        board->RGBFormat = format;
    }
}

static void setColors(struct BoardInfo* board asm("a0"), UWORD first asm("d0"), UWORD count asm("d1"))
{
    struct IntelCard* card = (APTR)board->CardData[0];
    if (board->RGBFormat == RGBFB_CLUT) {
        setIntelPalette(&card->hardware, &card->scanout, first, count, (const UBYTE*)board->CLUT);
    }
}

static LONG resolveClock(struct BoardInfo* board asm("a0"), struct ModeInfo* mode asm("a1"), ULONG requested asm("d0"),
    RGBFTYPE format asm("d7"))
{
    struct IntelCard* card = (APTR)board->CardData[0];
    if (!mode || !requested || !pixelBytes(board, format)) {
        return -1;
    }
    mode->PixelClock = card->scanout.panel.pixel_clock_hz;
    return 0;
}

static ULONG getClock(struct BoardInfo* board asm("a0"), struct ModeInfo* mode asm("a1"), ULONG index asm("d0"),
    RGBFTYPE format asm("d7"))
{
    (void)mode;
    struct IntelCard* card = (APTR)board->CardData[0];
    return index == 0 && pixelBytes(board, format) ? card->scanout.panel.pixel_clock_hz : 0;
}

static void setClock(struct BoardInfo* board asm("a0"))
{
    /* The one eDP timing uses the active link clock. */
    (void)board;
}

static void setMemoryMode(struct BoardInfo* board asm("a0"), RGBFTYPE format asm("d7"))
{
    /* All supported formats share the linear GGTT aperture. */
    (void)board;
    (void)format;
}

static BOOL syncState(struct BoardInfo* board asm("a0"), BOOL expected asm("d0"))
{
    (void)expected;
    struct IntelCard* card = (APTR)board->CardData[0];
    return intelVerticalBlank(&card->hardware, &card->scanout.panel);
}

static void waitSync(struct BoardInfo* board asm("a0"), BOOL end asm("d0"))
{
    struct IntelCard* card = (APTR)board->CardData[0];
    for (unsigned i = 0; i < 65536 && intelVerticalBlank(&card->hardware, &card->scanout.panel) == !!end; ++i) {
    }
}

static ULONG findDisplayFamily(struct GfxBase* GfxBase)
{
    for (ULONG family = 0x50000000; family < 0x60000000; family += 0x10000) {
        ULONG id = INVALID_ID;
        while ((id = NextDisplayInfo(id)) != (ULONG)INVALID_ID && (id & 0xffff0000) != family) {
        }
        if (id == (ULONG)INVALID_ID) {
            return family | 0x1000;
        }
    }
    return INVALID_ID;
}

static BOOL initCard(struct BoardInfo* board asm("a0"), const char** tooltypes asm("a1"),
    struct IntelBase* base asm("a6"))
{
    (void)tooltypes;
    struct IntelCard* card = findInstance(base, board);
    if (!card || card->initialized || board->CardData[0] || board->BoardNum > 9) {
        return FALSE;
    }
    struct ExecBase* SysBase = base->card.ExecBase;
    struct GfxBase* GfxBase = (APTR)OpenLibrary("graphics.library", 39);
    if (!GfxBase) {
        return FALSE;
    }
    ULONG id = findDisplayFamily(GfxBase);
    CloseLibrary((APTR)GfxBase);
    if (id == (ULONG)INVALID_ID ||
        board->ResolutionsList.mlh_Head != (APTR)&board->ResolutionsList.mlh_Tail) {
        return FALSE;
    }
    struct LibResolution* resolution = AllocVec(sizeof(*resolution), MEMF_PUBLIC | MEMF_CLEAR);
    struct ModeInfo* rgb565 = AllocVec(sizeof(*rgb565), MEMF_PUBLIC | MEMF_CLEAR);
    struct ModeInfo* xrgb = AllocVec(sizeof(*xrgb), MEMF_PUBLIC | MEMF_CLEAR);
    struct ModeInfo* indexed = NULL;
    if (card->scanout.indexed_supported) {
        indexed = AllocVec(sizeof(*indexed), MEMF_PUBLIC | MEMF_CLEAR);
    }
    if (!resolution || !rgb565 || !xrgb || (card->scanout.indexed_supported && !indexed)) {
        FreeVec(indexed);
        FreeVec(xrgb);
        FreeVec(rgb565);
        FreeVec(resolution);
        return FALSE;
    }

    board->CardBase = &base->card;
    board->ExecBase = SysBase;
    board->BoardName = (APTR)board_name;
    board->BoardType = BT_Prototype7;
    board->GraphicsControllerType = GCT_Unknown;
    board->PaletteChipType = PCT_Unknown;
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
    board->CalculateMemory = _Generic(board->CalculateMemory,
        __typeof__(&calculateMemory): calculateMemory,
        __typeof__(&calculateMemoryWithD1): calculateMemoryWithD1);
    board->GetCompatibleFormats = compatibleFormats;
    board->SetDisplay = setDisplay;
    board->ResolvePixelClock = resolveClock;
    board->GetPixelClock = getClock;
    board->SetClock = setClock;
    board->WaitVerticalSync = waitSync;
    board->GetVSyncState = syncState;

    const struct IntelPanelTiming* panel = &card->scanout.panel;
    CopyMem("P96-0:", resolution->P96ID, sizeof(resolution->P96ID));
    resolution->P96ID[4] += board->BoardNum;
    resolution->Node.ln_Name = resolution->P96ID;
    CopyMem((APTR)board_name, resolution->Name, sizeof(board_name));
    resolution->DisplayID = id;
    resolution->Width = panel->width;
    resolution->Height = panel->height;
    resolution->Flags = P96F_PUBLIC;
    resolution->BoardInfo = board;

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

    AddTail((struct List*)&board->ResolutionsList, &resolution->Node);
    card->visible = TRUE;
    card->initialized = TRUE;
#ifndef INTEL_FIXTURE
    if (!(board->Flags & BIF_NOBLITTER)) {
        installIntelBlitter(&card->blitter, &card->hardware, &card->scanout, board);
    }
#endif
    publishIntelEdid(&card->hardware, board->BoardNum);
#ifdef INTEL_RTG3D_AUTO_TRIAL
    struct Library* registry = OpenLibrary("rtg3d.library", RTG3D_ABI_VERSION);
    if (registry && intelRTGTrialRegistration(&card->trial, &base->card.LibBase, board, registry, TRUE) != RTG3D_OK) {
        CloseLibrary(registry);
    }
#endif
    return TRUE;
}

static APTR openLib(ULONG version asm("d0"), struct IntelBase* base asm("a6"))
{
    (void)version;
    ++base->card.LibBase.lib_OpenCnt;
    base->card.LibBase.lib_Flags &= ~LIBF_DELEXP;
    return base;
}

static BPTR expungeLib(struct IntelBase* base asm("a6"))
{
    struct ExecBase* SysBase = base->card.ExecBase;

    base->card.LibBase.lib_Flags |= LIBF_DELEXP;
    if (base->card.LibBase.lib_OpenCnt) {
        return 0;
    }
    while (base->boards.lh_Head->ln_Succ) {
        struct IntelCard* card = (APTR)base->boards.lh_Head;
        // P96 retains initialized callbacks and video-memory allocations.
        if (card->initialized) {
            return 0;
        }
        releaseIntelScanout(&card->hardware, &card->scanout);
        closeIntelGraphics(&card->hardware);
        CloseLibrary(card->hardware.pci);
        Remove(&card->node);
        FreeMem(card, sizeof(*card));
    }
    BPTR seglist = (ULONG)base->card.SegList;

    Remove(&base->card.LibBase.lib_Node);
    ULONG negative = base->card.LibBase.lib_NegSize;

    FreeMem((UBYTE*)base - negative, negative + base->card.LibBase.lib_PosSize);
    return seglist;
}

static BPTR closeLib(struct IntelBase* base asm("a6"))
{
    if (base->card.LibBase.lib_OpenCnt) {
        --base->card.LibBase.lib_OpenCnt;
    }
    return base->card.LibBase.lib_Flags & LIBF_DELEXP ? expungeLib(base) : 0;
}

static ULONG reserved(void)
{
    return 0;
}

static APTR initLib(struct IntelBase* base asm("d0"), BPTR seglist asm("a0"), struct ExecBase* SysBase asm("a6"))
{
    base->card.LibBase.lib_Revision = LIBRARY_REVISION;
    base->card.ExecBase = SysBase;
    base->card.SegList = (__typeof__(base->card.SegList))seglist;
    base->card.Name = (APTR)board_name;
    base->boards.lh_Head = (APTR)&base->boards.lh_Tail;
    base->boards.lh_TailPred = (APTR)&base->boards.lh_Head;
    return base;
}

#ifndef INTEL_FIXTURE
struct Intel3DContext* openIntel3DOnBoard(struct Library* library, const struct RenderInfo* surface,
    UWORD width, UWORD height)
{
    if (!library || !surface || !surface->Memory || surface->BytesPerRow <= 0 ||
        !width || !height || width > 4096 || height > 4096) {
        return NULL;
    }

    struct IntelBase* base = (struct IntelBase*)library;
    struct ExecBase* SysBase = base->card.ExecBase;
    for (struct Node* node = base->boards.lh_Head; node->ln_Succ; node = node->ln_Succ) {
        struct IntelCard* card = (APTR)node;
        struct BoardInfo* board = card->board;
        uintptr_t bitmap = (uintptr_t)surface->Memory;
        uintptr_t start = (uintptr_t)board->MemoryBase;
        if (!card->initialized || board->CardBase != &base->card || board->CardData[0] != (ULONG)card ||
            bitmap < start || bitmap - start >= board->MemorySize) {
            continue;
        }

        ObtainSemaphore(&board->BoardLock);
        if (!card->render) {
            card->render = AllocMem(sizeof(*card->render), MEMF_PUBLIC | MEMF_CLEAR);
            if (card->render) {
                card->render->hardware = &card->hardware;
                card->render->scanout = &card->scanout;
                card->render->board = board;
            }
        }
        struct Intel3DContext* context = openIntel3D(card->render, surface->RGBFormat, width, height);
        ReleaseSemaphore(&board->BoardLock);
        return context;
    }
    return NULL;
}

#ifdef INTEL_RTG3D_TRIAL
static LONG trialRegistration(struct Library* registry asm("a0"), APTR memory asm("a1"),
    ULONG add asm("d0"), struct IntelBase* base asm("a6"))
{
    for (struct Node* node = base->boards.lh_Head; node->ln_Succ; node = node->ln_Succ) {
        struct IntelCard* card = (APTR)node;

        if (card->initialized && card->board->MemoryBase == memory) {
            return intelRTGTrialRegistration(&card->trial, &base->card.LibBase, card->board, registry, add);
        }
    }

    return RTG3D_NO_PROVIDER;
}
#endif

static LONG panelBrightness(APTR memory asm("a0"), LONG percent asm("d0"), struct IntelBase* base asm("a6"))
{
    struct ExecBase* SysBase = base->card.ExecBase;

    for (struct Node* node = base->boards.lh_Head; node->ln_Succ; node = node->ln_Succ) {
        struct IntelCard* card = (APTR)node;
        if (!card->initialized || !memory || card->board->MemoryBase != memory) {
            continue;
        }

        ObtainSemaphore(&card->board->BoardLock);
        LONG result = intelBacklight(&card->hardware, percent);
        ReleaseSemaphore(&card->board->BoardLock);
        return result;
    }
    return -1;
}

static const struct Intel3DInterface* getIntel3DInterface(ULONG version asm("d0"))
{
    return version == INTEL_3D_INTERFACE_VERSION ? &intel3DInterface : NULL;
}
#else
/* This entry exists only in the separately named, uninstalled test Resident.
 * Work is requested by the companion CLI after P96 activated a real board. */
static void runTest(struct IntelBase* base asm("a6"), struct IntelFixtureReport* report asm("a0"),
    APTR front asm("a1"), ULONG request asm("d0"), const uint8_t* bundle asm("a2"),
    ULONG bundle_bytes asm("d1"))
{
    if (!report || request > INTEL_TEST_UNIFORM_SPLIT ||
        report->id != (request == INTEL_TEST_BLIT ? INTEL_BCS_FIXTURE_ID : INTEL_FIXTURE_ID)) {
        return;
    }
    bool recover = request == INTEL_TEST_RELEASE;
    report->step = INTEL_FIXTURE_ABSENT;
    struct ExecBase* SysBase = base->card.ExecBase;
    for (struct Node* n = base->boards.lh_Head; n->ln_Succ; n = n->ln_Succ) {
        struct IntelCard* card = (APTR)n;
        struct BoardInfo* board = card->board;
        if (!card->initialized || board->CardBase != &base->card || board->CardData[0] != (ULONG)card) {
            continue;
        }
        if (recover ? !card->pending_test : !front || (uintptr_t)front < (uintptr_t)board->MemoryBase ||
                (uintptr_t)front - (uintptr_t)board->MemoryBase >= board->MemorySize) {
            continue;
        }
        if (!AttemptSemaphore(&board->BoardLock)) {
            report->step = INTEL_FIXTURE_BUSY;
            return;
        }
        uint64_t pan = (uint64_t)(UWORD)board->YOffset * card->pitch + (ULONG)(UWORD)board->XOffset * card->bytes;
        if (recover || (card->selected && card->visible && card->panned && pan <= card->offset &&
                (uintptr_t)front - (uintptr_t)board->MemoryBase == card->offset - pan)) {
            runIntelFixture(&card->pending_test, &card->hardware, &card->scanout, board, card->offset,
                card->pitch, request, report, bundle, bundle_bytes);
        }
        ReleaseSemaphore(&board->BoardLock);
        return;
    }
}
#endif

static const APTR functions[] = {openLib, closeLib, expungeLib, reserved, findCard, initCard,
#ifdef INTEL_FIXTURE
    runTest,
#else
    getIntel3DInterface,
#ifdef INTEL_RTG3D_TRIAL
    trialRegistration,
#else
    reserved,
#endif
    panelBrightness,
#endif
    (APTR)-1};
static const ULONG init_table[] = {sizeof(struct IntelBase), (ULONG)functions, 0, (ULONG)initLib};
