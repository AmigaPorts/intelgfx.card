/* SPDX-License-Identifier: MPL-2.0 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct IntelMip {
    uint16_t x, y, width, height;
};

struct IntelMipLayout {
    uint32_t pitch, rows, bytes;
    unsigned levels;
    struct IntelMip level[15];
};

bool intelMipLayout(unsigned width, unsigned height, unsigned levels, struct IntelMipLayout* result);

#include "render_surface.h"
bool encodeIntelMipImage(const struct IntelRenderSurface* image, unsigned levels, uint8_t bytes[64]);
