/* SPDX-License-Identifier: MPL-2.0 */
#include "render_queue.h"
#include "scanout.h"

bool locateIntelRcsRegion(struct IntelGraphics* card, const struct IntelScanout* scanout,
    void* allocation, uint32_t allocation_bytes, struct IntelRcsRegion* region)
{
    if (!card || !scanout || !scanout->memory || !allocation || !region) {
        return false;
    }

    uintptr_t base = (uintptr_t)scanout->memory;
    uintptr_t address = (uintptr_t)allocation;
    if (address < base || address - base > scanout->memory_size) {
        return false;
    }

    uint32_t offset = address - base;
    if (allocation_bytes > scanout->memory_size - offset ||
        (allocation_bytes && allocation_bytes - 1 > UINTPTR_MAX - address)) {
        return false;
    }

    /* Align in GPU address space. The pointer returned by AllocCardMem may
     * need leading padding. The caller retains the original allocation handle. */
    uint64_t start = (uint64_t)scanout->gpu_base + offset;
    uint32_t skip = (0U - (uint32_t)start) & 4095;
    if (skip > allocation_bytes || address > UINTPTR_MAX - skip) {
        return false;
    }

    uint32_t bytes = (allocation_bytes - skip) & ~4095U;
    start += skip;
    if (!bytes || (address + skip) % 4 || start + bytes > (UINT64_C(1) << 32)) {
        return false;
    }

    ULONG physical;
    if (!readIntelGttPage(card, start >> 12, &physical) ||
        (uint64_t)physical + bytes > (UINT64_C(1) << 32)) {
        return false;
    }
    for (uint32_t page = 1; page < bytes / 4096; ++page) {
        ULONG next;
        if (!readIntelGttPage(card, (start >> 12) + page, &next) || next != physical + page * 4096) {
            return false;
        }
    }

    *region = (struct IntelRcsRegion){(volatile uint32_t*)(address + skip), (uint32_t)start, physical, bytes};
    return true;
}

static uint32_t readRcsRegister(void* owner, uint32_t reg)
{
    ULONG value;
    return readIntelDisplay(owner, reg, &value) ? value : UINT32_MAX;
}

static void writeRcsRegister(void* owner, uint32_t reg, uint32_t value)
{
    writeIntelDisplay(owner, reg, value);
}

bool bindIntelRcsRegisters(struct IntelGraphics* card, struct IntelRcsRegisters* regs)
{
    if (!card || !card->device || !card->pci || card->device->owner != &card->owner || !regs ||
        (!card->mmio && !card->index_port) || card->mmio_size < 0x130048) {
        return false;
    }

    *regs = (struct IntelRcsRegisters){card, readRcsRegister, writeRcsRegister};
    return true;
}
