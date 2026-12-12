/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum IntelRenderFormat {
    INTEL_RENDER_RGB565,
    INTEL_RENDER_BGRA8,
    INTEL_RENDER_RGBA8
};

/* A single-level, single-sample color attachment in an owned GPU mapping.
 * gpu_address and allocation_size describe the surface's suballocation.
 * mocs_index identifies a cache policy programmed by the engine owner. */
struct IntelRenderSurface {
    uint64_t gpu_address;
    uint64_t allocation_size;
    uint32_t width, height, pitch;
    enum IntelRenderFormat format;
    unsigned mocs_index;
};

/* Produces 64 bytes in GPU byte order. The binding table must point to a
 * 64-byte-aligned copy in the context's surface state heap. */
bool encodeIntelRenderSurface(const struct IntelRenderSurface* surface, uint8_t state[64]);
