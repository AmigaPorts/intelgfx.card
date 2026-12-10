/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_surface.h"

/* Upload the two arrays into distinct 64-byte-aligned suballocations of the
 * surface-state and dynamic-state heaps. Commands reference their offsets
 * relative to the engine owner's STATE_BASE_ADDRESS. */
struct IntelOffscreenState {
    uint32_t surface[24];
    uint32_t dynamic[48];
    uint32_t commands[10];
};

bool encodeIntelOffscreenTarget(const struct IntelRenderSurface* target,
    unsigned x, unsigned y, unsigned width, unsigned height, bool flip_y,
    uint32_t surface_offset, uint32_t dynamic_offset, struct IntelOffscreenState* state);
