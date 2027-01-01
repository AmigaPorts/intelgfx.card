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

struct IntelBoard {
    struct Node node;
    struct IntelGraphics hardware;
    struct IntelScanout scanout;
    struct IntelBlitter blitter;
    struct BoardInfo* info;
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

#include "panel.h"

struct IntelBase {
    struct CardBase card;
    struct List boards;
};

const struct Resident cardResident __attribute__((used, aligned(2))) = {RTC_MATCHWORD, (struct Resident*)&cardResident,
    (APTR)&rom_end, RTF_AUTOINIT, LIBRARY_VERSION, NT_LIBRARY, 0, (APTR)device_name, (APTR)device_id, (APTR)init_table};

static struct IntelBoard* findInstance(struct IntelBase* base, struct BoardInfo* board)
{
    for (struct Node* node = base->boards.lh_Head; node->ln_Succ; node = node->ln_Succ) {
        struct IntelBoard* card = (APTR)node;

        if (card->info == board) {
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
    struct IntelBoard* card = AllocMem(sizeof(*card), MEMF_PUBLIC | MEMF_CLEAR);
    if (card) {
        struct pci_dev* device = NULL;
        while ((device = pci_find_device(0x8086, 0x5917, device))) {
            if (!openIntelGraphics(&card->hardware, SysBase, PCIEBase, device)) {
                continue;
            }

            if (acquireIntelScanout(&card->hardware, &card->scanout)) {
                card->info = board;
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
    struct IntelBoard* card = findInstance(base, board);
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

    setPanelModes(board, resolution, panel, indexed, rgb565, xrgb);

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
        struct IntelBoard* card = (APTR)base->boards.lh_Head;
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
        struct IntelBoard* card = (APTR)node;
        struct BoardInfo* board = card->info;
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
        struct IntelBoard* card = (APTR)node;

        if (card->initialized && card->info->MemoryBase == memory) {
            return intelRTGTrialRegistration(&card->trial, &base->card.LibBase, card->info, registry, add);
        }
    }

    return RTG3D_NO_PROVIDER;
}
#endif

static LONG panelBrightness(APTR memory asm("a0"), LONG percent asm("d0"), struct IntelBase* base asm("a6"))
{
    struct ExecBase* SysBase = base->card.ExecBase;

    for (struct Node* node = base->boards.lh_Head; node->ln_Succ; node = node->ln_Succ) {
        struct IntelBoard* card = (APTR)node;
        if (!card->initialized || !memory || card->info->MemoryBase != memory) {
            continue;
        }

        ObtainSemaphore(&card->info->BoardLock);
        LONG result = intelBacklight(&card->hardware, percent);
        ReleaseSemaphore(&card->info->BoardLock);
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
        struct IntelBoard* card = (APTR)n;
        struct BoardInfo* board = card->info;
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
