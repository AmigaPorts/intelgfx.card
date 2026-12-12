/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_surface.h"

/* Single mip, single 2D slice in a private linear GPU allocation. */
bool encodeIntelSampledImage(const struct IntelRenderSurface* image, uint8_t bytes[64]);
