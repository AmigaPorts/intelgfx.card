/* SPDX-License-Identifier: MPL-2.0 AND MIT
 *
 * The logical register layout is based on Mesa's intel/tools/gfx8_context.h.
 * Copyright © 2018 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */
#include "render_queue.h"
#include "render_memory.h"
#include "blitter_copy.h"

/* Kaby Lake PRM, vols. 2a, 2c, 2d and 6. The hardware needs its status and
 * save image at LRCA, the first register list at LRCA+4096. Ring and fence
 * live on separate pages. Each submission consumes one 64-byte ring slot. */
enum {
    CONTEXT_WORD = 1024,
    RING_WORD = INTEL_RCS_CONTEXT_PAGES * 1024,
    FENCE_WORD = RING_WORD + 1024,
    CS_MODE = 0x29c,
    CS_ELSP = 0x230,
    CS_STATUS = 0x234,
    CS_CSB = 0x370,
    CS_CSB_POINTER = 0x3a0,
    CS_IDLE_MASK = (3 << 14) | (7 << 2)
};

static bool overlaps(uint64_t a, uint32_t a_size, uint64_t b, uint32_t b_size)
{
    return a < b + b_size && b < a + a_size;
}

static bool goodRegion(const struct IntelRcsRegion* region, uint32_t bytes)
{
    return region && region->cpu && !((uintptr_t)region->cpu & 3) && !(region->physical & 4095) &&
        !(region->ggtt & 4095) && bytes && region->bytes >= bytes &&
        region->physical <= (UINT64_C(1) << 39) - bytes &&
        region->ggtt <= (UINT64_C(1) << 32) - bytes;
}

static bool initCommandQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegion* storage,
    const struct IntelRcsRegion* tables, const struct IntelRcsMapping* mappings, unsigned count,
    uint32_t context_id, uint32_t power_clock, bool blitter)
{
    unsigned queue_bytes = blitter ? INTEL_BCS_QUEUE_BYTES : INTEL_RCS_QUEUE_BYTES;
    unsigned ring_page = blitter ? INTEL_BCS_CONTEXT_PAGES : INTEL_RCS_CONTEXT_PAGES;
    uint32_t table_bytes = sizeIntelRcsTables(mappings, count);
    if (!queue || queue->storage.cpu || !context_id || context_id > 0x1fffff ||
        !goodRegion(storage, queue_bytes) || !goodRegion(tables, table_bytes) ||
        overlaps(storage->physical, queue_bytes, tables->physical, table_bytes) ||
        overlaps(storage->ggtt, queue_bytes, tables->ggtt, table_bytes)) {
        return false;
    }

    for (unsigned i = 0; i < count; ++i) {
        if (overlaps(storage->physical, queue_bytes, mappings[i].physical, mappings[i].bytes)) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (overlaps(mappings[i].physical, mappings[i].bytes, mappings[j].physical, mappings[j].bytes)) {
                return false;
            }
        }
    }
    if (!buildIntelRcsTables(tables, mappings, count)) {
        return false;
    }

    volatile uint32_t* memory = storage->cpu;
    for (unsigned i = 0; i < queue_bytes / 4; ++i) {
        memory[i] = 0;
    }

    /* Context restore executes LRIs at fixed offsets; the zero gaps are
     * MI_NOOPs. The ring length field encodes (ring bytes - 4096). */
    volatile uint32_t* image = memory + CONTEXT_WORD;
    static const uint16_t ring_registers[] = {
        0x2244, 0x2034, 0x2030, 0x2038, 0x203c, 0x2168, 0x2140,
        0x2110, 0x211c, 0x2114, 0x2118, 0x21c0, 0x21c4, 0x21c8
    };
    static const uint16_t table_registers[] = {
        0x23a8, 0x228c, 0x2288, 0x2284, 0x2280, 0x227c, 0x2278, 0x2274, 0x2270
    };
    unsigned adjustment = blitter ? 0x20000 : 0;
    unsigned ring_count = blitter ? 11 : 14;
    image[1] = intelGpuWord(0x11001000 | (2 * ring_count - 1));
    for (unsigned i = 0; i < ring_count; ++i) {
        image[2 + 2 * i] = intelGpuWord(adjustment + ring_registers[i]);
    }
    image[3] = intelGpuWord(0x00090009); /* Inhibit restoring uninitialized engine state. */
    image[9] = intelGpuWord(storage->ggtt + ring_page * 4096);
    image[11] = intelGpuWord(1); /* Valid 4 KiB ring. */

    unsigned header = blitter ? 32 : 33;
    image[header] = intelGpuWord(0x11001011);
    for (unsigned i = 0; i < sizeof(table_registers) / sizeof(table_registers[0]); ++i) {
        image[header + 1 + 2 * i] = intelGpuWord(adjustment + table_registers[i]);
    }
    image[header + 16] = intelGpuWord(tables->physical >> 32);
    image[header + 18] = intelGpuWord((uint32_t)tables->physical);
    if (blitter) {
        image[63] = intelGpuWord(0x05000000);
    } else {
        image[65] = intelGpuWord(0x11000001);
        image[66] = intelGpuWord(0x20c8);
        image[67] = intelGpuWord(power_clock);
        image[68] = intelGpuWord(0x05000000);
    }

    *queue = (struct IntelRcsQueue){.storage = *storage, .mappings = mappings,
        .mapping_count = count, .id = context_id, .blitter = blitter};
    return true;
}

bool initIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegion* storage,
    const struct IntelRcsRegion* tables, const struct IntelRcsMapping* maps, unsigned count, uint32_t id, uint32_t power)
{
    return initCommandQueue(queue, storage, tables, maps, count, id, power, false);
}

bool initIntelBcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegion* storage,
    const struct IntelRcsRegion* tables, const struct IntelRcsMapping* maps, unsigned count, uint32_t id)
{
    return initCommandQueue(queue, storage, tables, maps, count, id, 0, true);
}

static bool submitCommandQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs,
    unsigned batch_mapping, const struct IntelRcsRegion* commands, uint32_t offset, uint32_t bytes)
{
    if (!queue || !queue->storage.cpu || !queue->enabled || queue->pending || !regs || !regs->read || !regs->write ||
        batch_mapping >= queue->mapping_count ||
        (!queue->blitter && queue->initial_state == INTEL_CONTEXT_SAVED && queue->state_mapping == batch_mapping) ||
        (queue->initial_state == INTEL_CONTEXT_INITIALIZING && (queue->sequence || queue->state_mapping != batch_mapping))) {
        return false;
    }

    const struct IntelRcsMapping* batch = &queue->mappings[batch_mapping];
    if (batch->writable || (offset & 7) || !bytes || (bytes & 3) || offset > batch->bytes ||
        bytes > batch->bytes - offset || !goodRegion(commands, batch->bytes) ||
        commands->physical != batch->physical ||
        intelGpuWord(commands->cpu[(offset + bytes) / 4 - 1]) != 0x05000000) {
        return false;
    }
    unsigned base = queue->blitter ? 0x22000 : 0x2000;
    unsigned ring_word = queue->blitter ? INTEL_BCS_CONTEXT_PAGES * 1024 : RING_WORD;
    unsigned fence_word = ring_word + 1024;
    uint32_t mode = regs->read(regs->owner, base + CS_MODE);
    if (mode == UINT32_MAX || !(mode & (1U << 15)) ||
        regs->read(regs->owner, base + 0x80) != queue->storage.ggtt + 4 * (fence_word + 1024) ||
        (regs->read(regs->owner, base + CS_STATUS) & CS_IDLE_MASK)) {
        return false;
    }

    uint32_t csb = regs->read(regs->owner, base + CS_CSB_POINTER);
    uint32_t latest = csb & 7;
    /* The hardware reset value for the last writer is 7, so the first new
     * event occupies entry zero. Never consume a previous owner's events. */
    if (csb == UINT32_MAX || latest == 6 || (queue->blitter && queue->sequence && latest == 7) ||
        (latest != 7 && latest != ((csb >> 8) & 7))) {
        return false;
    }

    volatile uint32_t* memory = queue->storage.cpu;
    bool first_context = queue->initial_state == INTEL_CONTEXT_INITIALIZING;
    uint32_t tail = (queue->tail + (first_context ? 128U : 64U)) & 4095;
    volatile uint32_t* ring = memory + ring_word + queue->tail / 4;
    if (first_context) {
        ring += 16; /* First slot holds the privileged KBL workaround register writes. */
    } else if (!queue->tail) {
        /* On wrap, erase the old initial slot's workarounds beyond the fence. */
        for (unsigned i = 10; i < 16; ++i) {
            ring[i] = 0;
        }
    }
    uint64_t address = batch->address + offset;
    uint32_t sequence = queue->sequence + 1;
    if (!sequence) {
        sequence = 1;
    }

    /* The trusted ring enters the read-only PPGTT batch. On return BCS uses
     * MI_FLUSH_DW to complete the blit; RCS uses PIPE_CONTROL to flush the
     * render, depth and data caches. Both write a GGTT completion QWord. */
    ring[0] = intelGpuWord(0x18800101); /* MI_BATCH_BUFFER_START, PPGTT */
    ring[1] = intelGpuWord((uint32_t)address);
    ring[2] = intelGpuWord(address >> 32);
    ring[3] = 0;
    if (queue->blitter) {
        _Alignas(4) uint32_t fence[5];
        if (!encodeIntelBcsFence(&queue->storage, 4 * fence_word, sequence, fence, 5)) {
            return false;
        }
        for (unsigned i = 0; i < 5; ++i) {
            ring[4 + i] = fence[i];
        }
    } else {
        ring[4] = intelGpuWord(0x7a000004); /* PIPE_CONTROL */
        ring[5] = intelGpuWord((1U << 24) | (1U << 20) | (1U << 14) | (1U << 12) | (1U << 5) | 1);
        ring[6] = intelGpuWord(queue->storage.ggtt + fence_word * 4);
        ring[7] = 0;
        ring[8] = intelGpuWord(sequence);
        ring[9] = intelGpuWord(~sequence);
        /* Remaining six dwords in each slot are permanent MI_NOOP. */
    }
    memory[fence_word] = 0;
    memory[fence_word + 1] = 0;
    memory[CONTEXT_WORD + 7] = intelGpuWord(tail);
    /* A read through the uncached PCI aperture drains posted writes before
     * the final submit-port dword can hand ownership to the engine. */
    if (intelGpuWord(memory[CONTEXT_WORD + 7]) != tail) {
        return false;
    }

    queue->csb_start = latest;
    queue->sequence = sequence;
    queue->tail = tail;
    queue->pending = true;
    regs->write(regs->owner, base + CS_ELSP, 0);
    regs->write(regs->owner, base + CS_ELSP, 0);
    regs->write(regs->owner, base + CS_ELSP, queue->id);
    regs->write(regs->owner, base + CS_ELSP, queue->storage.ggtt | 0x119); /* Legacy 48-bit PPGTT. */
    /* Drain the four posted MMIO writes before returning. Once submitted,
     * even a failed read cannot establish that the engine missed the request. */
    (void)regs->read(regs->owner, base + CS_STATUS);
    return true;
}

bool submitIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs,
    unsigned mapping, const struct IntelRcsRegion* commands, uint32_t offset, uint32_t bytes)
{
    return queue && !queue->blitter && submitCommandQueue(queue, regs, mapping, commands, offset, bytes);
}

bool submitIntelBcsCopy(struct IntelRcsEngine* engine, unsigned mapping, const struct IntelRcsRegion* upload,
    const struct IntelBltSurface* src, const struct IntelBltSurface* dst, struct IntelBltRect rect,
    unsigned x, unsigned y, unsigned cpp, unsigned scratch)
{
    if (!engine || !engine->queue || !engine->regs || !engine->gt_wake) {
        return false;
    }
    struct IntelRcsQueue* q = engine->queue;
    if (!q->blitter || !q->enabled || !q->pinned || q->pending || !src || !dst ||
        mapping >= q->mapping_count || src->mapping == mapping || dst->mapping == mapping || scratch == mapping) {
        return false;
    }
    const struct IntelRcsMapping* batch = &q->mappings[mapping];
    if (batch->writable || !goodRegion(upload, batch->bytes) || upload->physical != batch->physical) {
        return false;
    }

    _Alignas(4) uint32_t words[26];
    size_t count = encodeIntelBcsCopy(q->mappings, q->mapping_count, src, dst, rect, x, y, cpp, scratch, words, 26);
    if (!count) {
        return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        upload->cpu[i] = words[i];
    }
    return submitCommandQueue(q, engine->regs, mapping, upload, 0, 4 * count);
}

bool submitIntelBcsColor(struct IntelRcsEngine* engine, unsigned mapping, const struct IntelRcsRegion* upload,
    const struct IntelBltSurface* dst, struct IntelBltRect rect, unsigned cpp, enum IntelBltColorOp op, uint32_t color)
{
    if (!engine || !engine->queue || !engine->regs || !engine->gt_wake) {
        return false;
    }

    struct IntelRcsQueue* q = engine->queue;
    if (!q->blitter || !q->enabled || !q->pinned || q->pending || !dst ||
        mapping >= q->mapping_count || dst->mapping == mapping) {
        return false;
    }

    const struct IntelRcsMapping* batch = &q->mappings[mapping];
    if (batch->writable || !goodRegion(upload, batch->bytes) || upload->physical != batch->physical) {
        return false;
    }

    _Alignas(4) uint32_t words[8];
    size_t count = encodeIntelBcsColor(q->mappings, q->mapping_count, dst, rect, cpp, op, color, words, 8);
    if (!count) {
        return false;
    }

    for (unsigned i = 0; i < count; ++i) {
        upload->cpu[i] = words[i];
    }
    return submitCommandQueue(q, engine->regs, mapping, upload, 0, 4 * count);
}

static bool pollCommandQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, unsigned polls)
{
    if (!queue || !queue->storage.cpu || !regs || !regs->read || !regs->write) {
        return false;
    }
    if (!queue->pending) {
        return true;
    }

    unsigned base = queue->blitter ? 0x22000 : 0x2000;
    unsigned fence_word = queue->blitter ? (INTEL_BCS_CONTEXT_PAGES + 1) * 1024 : FENCE_WORD;
    volatile uint32_t* memory = queue->storage.cpu;
    while (polls--) {
        if (intelGpuWord(memory[fence_word]) == queue->sequence &&
            intelGpuWord(memory[fence_word + 1]) == ~queue->sequence &&
            (!queue->blitter || regs->read(regs->owner, base + 0x80) == queue->storage.ggtt + (fence_word + 1024) * 4) &&
            !(regs->read(regs->owner, base + CS_STATUS) & CS_IDLE_MASK) &&
            (intelGpuWord(memory[CONTEXT_WORD + 5]) & 0x001ffffcU) == queue->tail) {
            uint32_t slot = regs->read(regs->owner, base + CS_CSB_POINTER) & 7;
            if (slot < 6 && slot != queue->csb_start) {
                uint32_t event = regs->read(regs->owner, base + CS_CSB + slot * 8);
                uint32_t id = regs->read(regs->owner, base + CS_CSB + slot * 8 + 4);
                if (event != UINT32_MAX && (event & 31) == 0x18 && id == queue->id) {
                    regs->write(regs->owner, base + CS_CSB_POINTER, (7U << 24) | (slot << 8));
                    if (queue->initial_state == INTEL_CONTEXT_INITIALIZING ||
                        (queue->blitter && queue->initial_state == INTEL_CONTEXT_COLD)) {
                        /* The engine has saved its complete context. Keep
                         * sync-switch inhibit and allow engine-state restore. */
                        uint32_t control = intelGpuWord(memory[CONTEXT_WORD + 3]);
                        memory[CONTEXT_WORD + 3] = intelGpuWord((control & ~1U) | (1U << 16));
                        queue->initial_state = INTEL_CONTEXT_SAVED;
                    }
                    queue->pending = false;
                    return true;
                }
            }
        }
    }
    return false;
}

bool pollIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, unsigned polls)
{
    return queue && !queue->blitter && pollCommandQueue(queue, regs, polls);
}

bool pollIntelBcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, unsigned polls)
{
    return queue && queue->blitter && pollCommandQueue(queue, regs, polls);
}

bool releaseIntelBcsQueue(struct IntelRcsQueue* queue)
{
    if (!queue || !queue->blitter || queue->pinned || queue->pending) {
        return false;
    }
    *queue = (struct IntelRcsQueue){0};
    return true;
}

bool releaseIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, unsigned polls)
{
    if (!queue || queue->blitter || queue->pinned || (queue->pending && !pollIntelRcsQueue(queue, regs, polls))) {
        return false;
    }

    *queue = (struct IntelRcsQueue){0};
    return true;
}
