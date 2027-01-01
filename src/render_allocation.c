/* SPDX-License-Identifier: MPL-2.0 */
#include "render_probe.h"
#include "scanout.h"
#include "render_board.h"

bool releaseIntelRcsProbe(struct IntelRcsProbe* probe, struct BoardInfo* board, unsigned polls)
{
    if (!probe || !board || !board->FreeCardMem || !polls ||
        !closeIntelRcsEngine(&probe->engine, polls) ||
        !releaseIntelRcsQueue(&probe->queue, &probe->regs, polls)) {
        return false;
    }

    if (probe->allocation) {
        freeIntelCardMemory(board, probe->allocation);
        probe->allocation = 0;
    }

    return true;
}

enum IntelRcsProbeResult verifyIntelRcsBoard(struct IntelRcsProbe* probe,
    struct IntelGraphics* card, const struct IntelScanout* scanout, struct BoardInfo* board, unsigned polls)
{
    if (!probe || probe->allocation || probe->queue.storage.cpu || !scanout || !board ||
        !polls || !board->AllocCardMem || !board->FreeCardMem ||
        board->MemoryBase != (void*)scanout->memory || board->MemorySize != scanout->memory_size ||
        !bindIntelRcsRegisters(card, &probe->regs)) {
        return INTEL_RCS_PROBE_FAILED;
    }

    UWORD command = intelRenderCommand(card, NULL);
    if (command == 0xffff || (command & 6U) != 6U) {
        return INTEL_RCS_PROBE_FAILED;
    }

    uint32_t bytes = INTEL_RCS_PROBE_BYTES + 4095;
    probe->allocation = allocIntelCardMemory(board, bytes);
    if (!probe->allocation) {
        return INTEL_RCS_PROBE_FAILED;
    }

    struct IntelRcsRegion workspace;
    enum IntelRcsProbeResult result = INTEL_RCS_PROBE_FAILED;
    if (locateIntelRcsRegion(card, scanout, probe->allocation, bytes, &workspace)) {
        probe->engine.power = &card->power;
        result = verifyIntelRcsCopy(probe, &workspace, polls);
    }

    if (result != INTEL_RCS_PROBE_PINNED) {
        freeIntelCardMemory(board, probe->allocation);
        probe->allocation = 0;
    }

    return result;
}
