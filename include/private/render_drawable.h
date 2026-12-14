/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_queue.h"
#include "render_surface.h"

/* Tile-free color target in an initialized board's verified stolen pages.
 * The caller keeps the P96 bitmap locked until the GPU has retired, then
 * unlocks it. The page mapping and color attachment refer to the same bytes
 * even if P96 placed the first pixel at an offset within the initial page. */
bool describeIntelDrawable(uintptr_t board_cpu, uint64_t board_physical, uint32_t board_bytes,
    uintptr_t memory, uint32_t pitch, unsigned width, unsigned height, enum IntelRenderFormat format,
    unsigned mocs, uint64_t ppgtt_page, struct IntelRcsMapping* mapping, struct IntelRenderSurface* target);

/* Split P96 memory around one page-aligned card-owned workspace. The
 * workspace contains the ring, PPGTT tables and shader upload allocations.
 * All other P96 allocations keep one address translation across draws. */
struct IntelP96Aperture {
    uintptr_t cpu;
    uint64_t physical, address;
    uint32_t bytes;
    struct IntelRcsMapping pixels[2];
    unsigned count;
};

bool initIntelP96Aperture(struct IntelP96Aperture* aperture, uintptr_t cpu,
    uint64_t physical, uint32_t bytes, uint64_t address, uint32_t reserved, uint32_t reserved_bytes);

/* Returns the pixel mapping index used for this attachment, or -1. */
int bindIntelP96Drawable(const struct IntelP96Aperture* aperture, uintptr_t memory, uint32_t pitch,
    unsigned width, unsigned height, enum IntelRenderFormat format, unsigned mocs,
    struct IntelRenderSurface* target);

/* Verify that the complete mip layout lies in a single P96 mapping. */
int bindIntelP96Image(const struct IntelP96Aperture* aperture, uintptr_t memory, uint32_t bytes,
    unsigned width, unsigned height, unsigned levels, unsigned mocs, struct IntelRenderSurface* image);
