/* SPDX-License-Identifier: MPL-2.0 */
#include "render_sampler.h"

/* Kaby Lake PRM, RENDER_SURFACE_STATE and SAMPLER_STATE. */
bool encodeIntelSampleState(const struct IntelSampleState* sample, uint8_t bytes[16])
{
    if (!sample || !bytes || (unsigned)sample->u > INTEL_TEXTURE_CLAMP ||
        (unsigned)sample->v > INTEL_TEXTURE_CLAMP) {
        return false;
    }

    /* Nearest and linear have the same values as their Boolean selectors.
     * With only LOD 0, mip filtering and both LOD bounds are zero. */
    uint32_t filter = (uint32_t)sample->linear_min << 14 |
        (uint32_t)sample->linear_mag << 17 |
        2U << 27; /* OpenGL preclamp. */
    uint32_t address = (uint32_t)sample->u << 6 | (uint32_t)sample->v << 3 |
        INTEL_TEXTURE_CLAMP;
    address |= (uint32_t)sample->linear_min * (1U << 15 | 1U << 17);
    address |= (uint32_t)sample->linear_mag * (1U << 16 | 1U << 18);

    const uint32_t words[4] = {filter, 0, 0, address};
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            bytes[i * 4 + j] = (uint8_t)(words[i] >> (j * 8));
        }
    }

    return true;
}
