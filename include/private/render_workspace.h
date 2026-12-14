/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_drawable.h"

enum {
    INTEL_RENDER_STREAMS = 2,
    INTEL_RENDER_DRAWS_PER_STREAM = 16,
    INTEL_RENDER_DRAW_HEAPS = INTEL_RENDER_STREAMS * INTEL_RENDER_DRAWS_PER_STREAM
};

enum IntelRenderAllocation {
    INTEL_RENDER_VERTICES, INTEL_RENDER_TEXELS, INTEL_RENDER_SYNC, INTEL_RENDER_INITIAL, INTEL_RENDER_PROGRAMS,
    INTEL_RENDER_FIRST_HEAP,
    INTEL_RENDER_FIRST_STREAM = INTEL_RENDER_FIRST_HEAP + INTEL_RENDER_DRAW_HEAPS,
    INTEL_RENDER_PIXELS = INTEL_RENDER_FIRST_STREAM + INTEL_RENDER_STREAMS
};

struct IntelUploadBudget {
    uint32_t instructions, vertices, texels, uniforms, programs;
};

/* The framebuffer mappings exclude the renderer's P96 allocation,
 * including its GGTT ring and page tables. The vertex mapping can use
 * separate system DMA memory. Draw input stays pinned through retirement. */
struct IntelRenderWorkspace {
    struct IntelRcsRegion control, tables;
    struct IntelRcsRegion storage[INTEL_RENDER_PIXELS];
    struct IntelRcsMapping maps[INTEL_RENDER_PIXELS + 2];
    struct IntelP96Aperture aperture;
    unsigned map_count;
};

uint32_t sizeIntelRenderWorkspace(const struct IntelUploadBudget* budget, uint32_t board_bytes, bool dma_vertices);
bool arrangeIntelRenderWorkspace(struct IntelRenderWorkspace* workspace, const struct IntelUploadBudget* budget,
    const struct IntelRcsRegion* owned, const struct IntelRcsRegion* vertices, uintptr_t board_cpu, uint32_t board_ggtt,
    uint64_t board_physical, uint32_t board_bytes);
