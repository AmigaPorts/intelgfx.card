/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "hardware.h"
#define __NOLIBBASE__

#ifdef __amigaos4__
#include <exec/emulation.h>
#include <interfaces/pcie.h>
#include "os4/board.h"

#ifndef __USE_INLINE__
#define __USE_INLINE__
#endif
#ifndef __NOGLOBALIFACE__
#define __NOGLOBALIFACE__
#endif
#include <proto/exec.h>

#define RENDER_EXEC(base) struct ExecIFace* IExec = (struct ExecIFace*)(base)->MainInterface

// On OS4 Classic the card's display callbacks can be PPC while RTG still
// supplies 68k memory vectors. Check both before accepting any allocation.
static inline APTR allocIntelCardMemory(struct BoardInfo* board, ULONG bytes)
{
    if (!board->ExecBase || !board->AllocCardMem || !board->FreeCardMem) {
        return NULL;
    }

    RENDER_EXEC(board->ExecBase);
    if (IsNative(board->AllocCardMem) || IsNative(board->FreeCardMem)) {
        return NULL;
    }

    // P96 Driver Development, AllocCardMem. Neither force nor system is set.
    const struct TagItem tags[] = {
        {ET_RegisterA0, (ULONG)board}, {ET_RegisterD0, bytes}, {ET_RegisterD1, FALSE}, {ET_RegisterD2, FALSE},
        {ET_RegisterD3, 0}, {ET_RegisterA1, 0}, {ET_RegisterD7, RGBFB_NONE}, {TAG_DONE, 0}};
    return (APTR)Emulate(board->AllocCardMem, tags);
}

static inline void freeIntelCardMemory(struct BoardInfo* board, APTR allocation)
{
    RENDER_EXEC(board->ExecBase);
    const struct TagItem tags[] = {
        {ET_RegisterA0, (ULONG)board}, {ET_RegisterA1, (ULONG)allocation}, {TAG_DONE, 0}};
    Emulate(board->FreeCardMem, tags);
}
#else
#include <boardinfo.h>
#include <proto/pcie.h>
#include <proto/exec.h>

#define RENDER_EXEC(base) struct ExecBase* SysBase = (base)

static inline __attribute__((always_inline)) APTR allocIntelCardMemory(struct BoardInfo* board, ULONG bytes)
{
    return board->AllocCardMem(board, bytes, FALSE, FALSE, 0, NULL, RGBFB_NONE);
}

static inline __attribute__((always_inline)) void freeIntelCardMemory(struct BoardInfo* board, APTR allocation)
{
    board->FreeCardMem(board, allocation);
}
#endif

static inline UWORD intelRenderCommand(struct IntelGraphics* card, UBYTE* revision)
{
#ifdef __amigaos4__
    struct PCIEIFace* pci = card->pci_iface;
    if (!pci || !card->device) {
        return 0xffff;
    }

    UWORD command = pci->pci_read_config_word(4, card->device);
    if (revision) {
        *revision = pci->pci_read_config_byte(8, card->device);
    }
#else
    struct Library* PCIEBase = card->pci;
    UWORD command = pci_read_config_word(4, card->device);
    if (revision) {
        *revision = pci_read_config_byte(8, card->device);
    }
#endif
    return command;
}
