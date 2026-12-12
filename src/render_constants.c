/* SPDX-License-Identifier: MPL-2.0 */
#include "render_constants.h"
#include "render_memory.h"

bool encodeIntelConstantSurface(uint64_t address, uint32_t bytes, unsigned mocs, uint32_t words[16])
{
    const uint64_t address_limit = UINT64_C(1) << 47;
    if (!words || ((uintptr_t)words & 3) || (address & 63) || (bytes & 63) || !bytes ||
        bytes > 65536 || address >= address_limit || bytes > address_limit - address || !mocs || mocs > 63) {
        return false;
    }

    /* Gen9 RENDER_SURFACE_STATE with buffer surface type, float4 sampler
     * fetches and byte addressing. Buffer dimensions encode bytes minus 1. */
    unsigned extent = bytes - 1;
    for (unsigned i = 0; i < 16; ++i) {
        words[i] = 0;
    }
    words[0] = intelGpuWord((4U << 29) | (1U << 16) | (1U << 14));
    words[1] = intelGpuWord(mocs << 25);
    words[2] = intelGpuWord((extent & 127) | ((extent >> 7) << 16));
    words[7] = intelGpuWord((4U << 25) | (5U << 22) | (6U << 19) | (7U << 16));
    words[8] = intelGpuWord((uint32_t)address);
    words[9] = intelGpuWord(address >> 32);
    return true;
}
