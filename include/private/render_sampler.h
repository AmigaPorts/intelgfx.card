/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum IntelTextureAddress {
    INTEL_TEXTURE_REPEAT,
    INTEL_TEXTURE_MIRROR,
    INTEL_TEXTURE_CLAMP
};

struct IntelSampleState {
    enum IntelTextureAddress u, v;
    bool linear_min, linear_mag;
    enum { INTEL_MIP_NONE, INTEL_MIP_NEAREST, INTEL_MIP_LINEAR } mip;
    unsigned last_level;
};

/* Encode a normalized sampler for a single-level, two-dimensional image.
 * The output uses GPU byte order. Place it in the dynamic state heap. */
bool encodeIntelSampleState(const struct IntelSampleState* sample, uint8_t bytes[16]);
