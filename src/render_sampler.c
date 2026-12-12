/* SPDX-License-Identifier: MPL-2.0 */
#include "render_sampler.h"

/* Kaby Lake PRM, RENDER_SURFACE_STATE and SAMPLER_STATE. */
bool encodeIntelSampleState(const struct IntelSampleState* sample, uint8_t bytes[16])
{
    if (!sample || !bytes || (unsigned)sample->u > INTEL_TEXTURE_CLAMP ||
        (unsigned)sample->v > INTEL_TEXTURE_CLAMP || (unsigned)sample->mip > INTEL_MIP_LINEAR ||
        sample->last_level > 14 || (sample->mip == INTEL_MIP_NONE && sample->last_level)) {
        return false;
    }

    /* MaxLOD is U4.8. The sampler uses normalized coordinates, with nearest
     * or trilinear filtering between levels when selected. */
    uint32_t filter = (uint32_t)sample->linear_min << 14 |
        (uint32_t)sample->linear_mag << 17 |
        (sample->mip == INTEL_MIP_LINEAR ? 3U : (unsigned)sample->mip) << 20 |
        2U << 27; /* OpenGL preclamp. */
    uint32_t address = (uint32_t)sample->u << 6 | (uint32_t)sample->v << 3 |
        INTEL_TEXTURE_CLAMP;
    address |= (uint32_t)sample->linear_min * (1U << 15 | 1U << 17);
    address |= (uint32_t)sample->linear_mag * (1U << 16 | 1U << 18);

    const uint32_t words[4] = {filter, sample->last_level << 16, 0, address};
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            bytes[i * 4 + j] = (uint8_t)(words[i] >> (j * 8));
        }
    }

    return true;
}
