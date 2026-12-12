/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_drawable.h"

enum IntelRenderAllocation {
    INTEL_RENDER_COMMANDS, INTEL_RENDER_VERTICES, INTEL_RENDER_TEXELS, INTEL_RENDER_SYNC,
    INTEL_RENDER_INITIAL, INTEL_RENDER_HEAP1, INTEL_RENDER_HEAP2, INTEL_RENDER_HEAP3,
    INTEL_RENDER_STREAM0, INTEL_RENDER_STREAM1, INTEL_RENDER_PIXELS
};

struct IntelUploadBudget {
    uint32_t instructions, vertices, texels, uniforms;
};

/* A single P96 allocation owned by the renderer. The framebuffer mappings
 * exclude that complete region, including the ring and page tables. The
 * read-only input regions remain pinned until their last submitted draw retires. */
struct IntelRenderWorkspace {
    struct IntelRcsRegion control, tables;
    struct IntelRcsRegion storage[INTEL_RENDER_PIXELS];
    struct IntelRcsMapping maps[INTEL_RENDER_PIXELS + 2];
    struct IntelP96Aperture aperture;
    unsigned map_count;
};

uint32_t sizeIntelRenderWorkspace(const struct IntelUploadBudget* budget, uint32_t board_bytes);
bool arrangeIntelRenderWorkspace(struct IntelRenderWorkspace* workspace, const struct IntelUploadBudget* budget,
    const struct IntelRcsRegion* owned, uintptr_t board_cpu, uint32_t board_ggtt,
    uint64_t board_physical, uint32_t board_bytes);
