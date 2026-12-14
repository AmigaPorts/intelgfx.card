/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_draw.h"
#include "texture_binding.h"
#include "render_pipeline.h"
#include "render_queue.h"
#include "render_target.h"

enum {
    INTEL_DRAW_SECOND_PASS_WORDS = 6 + 21 + 4 + 2 + 2 + 7,
    INTEL_DRAW_MAX_WORDS = 432 + INTEL_DRAW_SECOND_PASS_WORDS
};

struct IntelDrawConstants {
    const uint32_t* data[2]; /* Native-endian VS/PS uniform words. */
    unsigned words[2];
};

/* The initialized queue owns four disjoint PPGTT allocations for this draw.
 * Commands, surface state, dynamic state and EU instructions each start on
 * their own page within the read-only batch mapping. The trailing pages
 * retain the draw-owned copy of any constants. The sync mapping is a private writable
 * scratch page for PIPE_CONTROL post-sync writes, separate from the ring
 * completion fence. The queue retains every mapping until retirement. */
struct IntelOffscreenBatch {
    unsigned batch, vertices, target, sync;
    struct IntelRcsRegion upload;
    const struct IntelTextureBinding* textures;
    unsigned texture_count;
    const struct IntelDrawConstants* constants;
    unsigned instruction_mapping;
    uint32_t instruction_offset, instruction_bytes;
};

/* Serialized card owner only, after Gen9 context workarounds, L3/MOCS and
 * URB reservation. The CPU must finish its input uploads before calling.
 * Screen or display ownership is never acquired by this routine. */
bool submitIntelOffscreenDraw(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs,
    const struct IntelOffscreenBatch* buffers, const struct IntelRenderSurface* target,
    const struct IntelVertexDraw* draw, const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits,
    bool flip_y);

/* Encode only into a draw slot reserved exclusively by the caller. Other
 * slots may be running. Never reuse its state heaps before retirement. */
size_t encodeIntelOffscreenDraw(const struct IntelRcsQueue* queue,
    const struct IntelOffscreenBatch* buffers, const struct IntelRenderSurface* target,
    const struct IntelVertexDraw* draw, const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits,
    bool flip_y);

/* Use a separate command destination while maintaining the draw's private state
 * heap. If capacity is insufficient, return the required words without writing. */
size_t encodeIntelOffscreenDrawTo(const struct IntelRcsQueue* queue,
    const struct IntelOffscreenBatch* buffers, const struct IntelRenderSurface* target,
    const struct IntelVertexDraw* draw, const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits,
    bool flip_y, volatile uint32_t* commands, size_t capacity);
