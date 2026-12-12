/* SPDX-License-Identifier: MPL-2.0 */
#include "blend_state.h"

static unsigned factor(uint32_t value)
{
    switch (value) {
        case 0:      return 17; /* ZERO */
        case 1:      return 1;  /* ONE */
        case 0x0300: return 2;  /* SRC_COLOR */
        case 0x0301: return 18;
        case 0x0302: return 3;  /* SRC_ALPHA */
        case 0x0303: return 19;
        case 0x0304: return 4;  /* DST_ALPHA */
        case 0x0305: return 20;
        case 0x0306: return 5;  /* DST_COLOR */
        case 0x0307: return 21;
        case 0x0308: return 6;  /* SRC_ALPHA_SATURATE */
        case 0x8001: return 7;  /* CONSTANT_COLOR */
        case 0x8002: return 23;
        case 0x8003: return 8;  /* CONSTANT_ALPHA */
        case 0x8004: return 24;
        default:     return 0;
    }
}

static unsigned equation(uint32_t value)
{
    switch (value) {
        case 0x8006: return 0; /* ADD */
        case 0x800a: return 1; /* SUBTRACT */
        case 0x800b: return 2; /* REVERSE_SUBTRACT */
        case 0x8007: return 3; /* MIN */
        case 0x8008: return 4; /* MAX */
        default:     return 5;
    }
}

bool encodeIntelBlend(uint32_t src_rgb, uint32_t dst_rgb, uint32_t src_alpha,
    uint32_t dst_alpha, uint32_t eq_rgb, uint32_t eq_alpha,
    const float color[4], struct IntelBlendState* state)
{
    unsigned rs = factor(src_rgb), rd = factor(dst_rgb);
    unsigned as = factor(src_alpha), ad = factor(dst_alpha);
    unsigned re = equation(eq_rgb), ae = equation(eq_alpha);

    if (!color || !state || !rs || !rd || !as || !ad || re > 4 || ae > 4) {
        return false;
    }

    /* MIN and MAX compare unweighted source and destination values. */
    if (re >= 3) {
        rs = rd = 1;
    }
    if (ae >= 3) {
        as = ad = 1;
    }

    bool independent = rs != as || rd != ad || re != ae;
    state->header = (uint32_t)independent << 30;
    state->entry = UINT32_C(1) << 31 | rs << 26 | rd << 21 | re << 18 | as << 13 | ad << 8 | ae << 5;
    state->ps = 1U << 29 | as << 24 | ad << 19 | rs << 14 | rd << 9 | (uint32_t)independent << 7;
    for (unsigned i = 0; i < 4; ++i) {
        union { float f; uint32_t u; } channel = {.f = color[i]};
        state->constant[i] = channel.u;
    }
    return true;
}
