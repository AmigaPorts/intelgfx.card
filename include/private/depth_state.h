/* SPDX-License-Identifier: MPL-2.0 */
#ifndef INTEL_DEPTH_STATE_H
#define INTEL_DEPTH_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct IntelStencilFace {
    uint32_t compare, fail, depth_fail, pass;
    uint8_t reference, compare_mask, write_mask;
};

struct IntelDepthState {
    bool depth_test, depth_write, stencil_test;
    uint32_t compare;
    struct IntelStencilFace front, back;
};

#include "blend_state.h"

struct IntelRasterOptions {
    struct IntelBlendState blend;
    uint8_t mip_modes[16];
    bool has_viewport;
    int32_t viewport_x, viewport_y;
    uint32_t viewport_width, viewport_height;
    struct IntelDepthState tests;
    uint8_t color_mask;
    bool front_ccw, cull_front, cull_back;
    float depth_near, depth_far;
    bool depth_bias;
    float depth_offset_constant, depth_offset_scale;
};

bool encodeIntelDepthState(const struct IntelDepthState* state, uint32_t* words, size_t count);

#endif
