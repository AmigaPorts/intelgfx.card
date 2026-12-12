/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Contributions to Gen9 BLEND_STATE, BLEND_STATE_ENTRY, 3DSTATE_PS_BLEND,
 * and COLOR_CALC_STATE. Stored in CPU byte order until command assembly. */
struct IntelBlendState {
    uint32_t header, entry, ps, constant[4];
};

bool encodeIntelBlend(uint32_t src_rgb, uint32_t dst_rgb, uint32_t src_alpha,
    uint32_t dst_alpha, uint32_t eq_rgb, uint32_t eq_alpha,
    const float color[4], struct IntelBlendState* state);
