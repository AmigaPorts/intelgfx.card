/* SPDX-License-Identifier: MPL-2.0 */
// Library manager, display ID lookup and interface tables adapted from
// AmigaPorts/virtiogfx.card acce4d1, src/os4/resident.c (MPL-2.0).
#include "os4/board.h"
#include "programmable.h"
#include <interfaces/intelgfx.h>
#include <interfaces/pcie.h>
#include "render_alloc.h"

#include <stddef.h>
#include <dos/dos.h>
#include <graphics/displayinfo.h>
#include <interfaces/exec.h>
#include <interfaces/graphics.h>

static const char name[] = LIBRARY_NAME;
static const char id[] = VERSION_STRING;

struct IntelBase {
    struct Library library;
    struct ExecBase* sys;
    struct IntelBoard card;
    struct Intel3DDevice* render;
};

static ULONG obtain(struct Interface* self)
{
    return __atomic_fetch_add(&self->Data.RefCount, 1, __ATOMIC_RELAXED);
}

static ULONG release(struct Interface* self)
{
    return __atomic_fetch_sub(&self->Data.RefCount, 1, __ATOMIC_RELAXED);
}

static struct Library* openLibrary(struct LibraryManagerInterface* self, ULONG version)
{
    struct Library* library = self->Data.LibBase;
    if (version > library->lib_Version) {
        return NULL;
    }

    ++library->lib_OpenCnt;
    library->lib_Flags &= ~LIBF_DELEXP;
    return library;
}

// RTG keeps the board vectors after closing the library. Release only a
// discovery that never reached InitCard. Kickstart owns the module itself.
static void abandonBoard(struct IntelBoard* card)
{
    struct IntelGraphics* hardware = &card->hardware;
    struct ExecIFace* exec = (struct ExecIFace*)hardware->exec->MainInterface;
    releaseIntelScanout(hardware, &card->scanout);
    closeIntelGraphics(hardware);
    exec->CloseLibrary(hardware->pci);
    hardware->pci = NULL;
    card->info = NULL;
}

static APTR expungeLibrary(struct LibraryManagerInterface* self)
{
    struct IntelBase* base = (struct IntelBase*)self->Data.LibBase;
    if (!base->library.lib_OpenCnt && base->card.info && !base->card.initialized) {
        abandonBoard(&base->card);
    }
    return NULL;
}

static APTR closeLibrary(struct LibraryManagerInterface* self)
{
    struct Library* library = self->Data.LibBase;
    if (library->lib_OpenCnt && !--library->lib_OpenCnt) {
        return expungeLibrary(self);
    }
    return NULL;
}

static BOOL findCard(struct Interface* self, struct BoardInfo* board)
{
    struct IntelBase* base = (struct IntelBase*)self->Data.LibBase;
    struct IntelBoard* card = &base->card;
    struct ExecIFace* exec = (struct ExecIFace*)base->sys->MainInterface;

    if (!board || card->info) {
        return FALSE;
    }

    struct Library* library = exec->OpenLibrary("pcie.library", 2);
    if (!library) {
        library = exec->OpenLibrary("bcmpcie.library", 2);
    }
    if (!library) {
        return FALSE;
    }

    struct PCIEIFace* pci = (struct PCIEIFace*)exec->GetInterface(library, "main", 1, NULL);
    if (pci) {
        struct pci_dev* device = NULL;
        while ((device = pci->pci_find_device(0x8086, 0x5917, device))) {
            if (!openIntelGraphics(&card->hardware, base->sys, library, device)) {
                continue;
            }

            if (acquireIntelScanout(&card->hardware, &card->scanout)) {
                card->info = board;
                board->MemoryBase = card->scanout.memory;
                board->MemorySize = card->scanout.memory_size;
                board->MemorySpaceBase = board->MemoryBase;
                board->MemorySpaceSize = board->MemorySize;
                break;
            }
            closeIntelGraphics(&card->hardware);
        }
        exec->DropInterface((struct Interface*)pci);
    }

    if (!card->info) {
        exec->CloseLibrary(library);
        return FALSE;
    }
    return TRUE;
}

static ULONG displayFamily(struct ExecIFace* exec)
{
    ULONG result = INVALID_ID;
    struct Library* library = exec->OpenLibrary("graphics.library", 53);
    if (!library) {
        return INVALID_ID;
    }

    struct GraphicsIFace* graphics = (struct GraphicsIFace*)exec->GetInterface(library, "main", 1, NULL);
    if (graphics) {
        for (ULONG family = 0x50000000; family < 0x60000000; family += 0x10000) {
            ULONG mode = INVALID_ID;
            do {
                mode = graphics->NextDisplayInfo(mode);
            } while (mode != INVALID_ID && (mode & 0xffff0000) != family);

            if (mode == INVALID_ID) {
                result = family | 0x1000;
                break;
            }
        }
        exec->DropInterface((struct Interface*)graphics);
    }
    exec->CloseLibrary(library);
    return result;
}

static BOOL initCard(struct Interface* self, struct BoardInfo* board, STRPTR* toolTypes)
{
    (void)toolTypes;
    struct IntelBase* base = (struct IntelBase*)self->Data.LibBase;
    struct IntelBoard* card = &base->card;

    if (!board || board != card->info || card->initialized) {
        return FALSE;
    }

    struct ExecIFace* exec = (struct ExecIFace*)base->sys->MainInterface;
    if (!initIntelBoard(card, &base->library, displayFamily(exec))) {
        abandonBoard(card);
        board->MemoryBase = board->MemorySpaceBase = NULL;
        board->MemorySize = board->MemorySpaceSize = 0;
        return FALSE;
    }
    return TRUE;
}

struct Intel3DContext* openIntel3DOnBoard(struct Library* library, const struct RenderInfo* surface,
    UWORD width, UWORD height)
{
    if (!library || !surface || !surface->Memory || !surface->BytesPerRow ||
        !width || !height || width > 4096 || height > 4096) {
        return NULL;
    }

    struct IntelBase* base = (struct IntelBase*)library;
    struct IntelBoard* card = &base->card;
    struct BoardInfo* board = card->info;
    if (!card->initialized || !board || board->CardBase != library || board->CardData[0] != (ULONG)card) {
        return NULL;
    }

    uintptr_t bitmap = (uintptr_t)surface->Memory;
    uintptr_t start = (uintptr_t)board->MemoryBase;
    if (bitmap < start || bitmap - start >= board->MemorySize) {
        return NULL;
    }

    struct ExecIFace* exec = (struct ExecIFace*)base->sys->MainInterface;
    exec->ObtainSemaphore(&board->BoardLock);
    if (!base->render) {
        base->render = allocIntelRenderData(exec, sizeof(*base->render));
        if (base->render) {
            base->render->hardware = &card->hardware;
            base->render->scanout = &card->scanout;
            base->render->board = board;
        }
    }

    struct Intel3DContext* context = openIntel3D(base->render, surface->RGBFormat, width, height);
    exec->ReleaseSemaphore(&board->BoardLock);
    return context;
}

static const struct Intel3DInterface* getIntel3DInterface(struct IntelGfxIFace* self, ULONG version)
{
    (void)self;
    return version == INTEL_3D_INTERFACE_VERSION ? &intel3DInterface : NULL;
}

static const APTR managerMethods[] = {
    obtain, release, NULL, NULL, openLibrary, closeLibrary, expungeLibrary, NULL, (APTR)-1
};

static const APTR cardMethods[] = {obtain, release, NULL, NULL, findCard, initCard, (APTR)-1};

static const APTR renderMethods[] = {
    obtain, release, NULL, NULL, findCard, initCard, getIntel3DInterface, (APTR)-1
};

_Static_assert(sizeof(renderMethods) - sizeof(APTR) ==
    sizeof(struct IntelGfxIFace) - offsetof(struct IntelGfxIFace, Obtain), "Check the native Intel SFD");

static const struct TagItem managerTags[] = {
    {MIT_Name, (ULONG)"__library"},
    {MIT_VectorTable, (ULONG)managerMethods},
    {MIT_Version, 1},
    {TAG_DONE, 0}
};

static const struct TagItem cardTags[] = {
    {MIT_Name, (ULONG)"main"},
    {MIT_VectorTable, (ULONG)cardMethods},
    {MIT_Version, 1},
    {TAG_DONE, 0}
};

// RTG asks for main v1 by exact version, even when v2 has the same prefix.
static const struct TagItem renderTags[] = {
    {MIT_Name, (ULONG)"main"},
    {MIT_VectorTable, (ULONG)renderMethods},
    {MIT_Version, 2},
    {TAG_DONE, 0}
};

static const struct TagItem* const interfaces[] = {managerTags, cardTags, renderTags, NULL};

static const struct TagItem libraryTags[] = {
    {CLT_DataSize, sizeof(struct IntelBase)},
    {CLT_Interfaces, (ULONG)interfaces},
    {CLT_NoLegacyIFace, TRUE},
    {TAG_DONE, 0}
};

static APTR init(APTR unused, BPTR seglist, struct ExecBase* sys)
{
    (void)unused;
    (void)seglist;
    struct ExecIFace* exec = (struct ExecIFace*)sys->MainInterface;
    struct Library* library = exec->CreateLibrary(libraryTags);
    if (library) {
        struct IntelBase* base = (struct IntelBase*)library;
        base->sys = sys;
        library->lib_Node.ln_Type = NT_LIBRARY;
        library->lib_Node.ln_Name = (STRPTR)name;
        library->lib_Version = LIBRARY_VERSION;
        library->lib_Revision = LIBRARY_REVISION;
        library->lib_IdString = (STRPTR)id;
        exec->AddLibrary(library);
    }

    return library;
}

const struct Resident intelCard __attribute__((used)) = {RTC_MATCHWORD, (struct Resident*)&intelCard,
    (APTR)(&intelCard + 1), RTF_NATIVE | RTF_COLDSTART, LIBRARY_VERSION, NT_LIBRARY, 0,
    (STRPTR)name, (STRPTR)id, (APTR)init};
