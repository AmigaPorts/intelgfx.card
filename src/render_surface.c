/* SPDX-License-Identifier: MPL-2.0 */
#include "render_surface.h"

/* Intel Kaby Lake PRM, vol. 2d, RENDER_SURFACE_STATE. Each state dword is
 * little-endian even when the Amiga application runs on a big-endian CPU. */
static void storeWord(uint8_t* dest, uint32_t word)
{
    dest[0] = (uint8_t)word;
    dest[1] = (uint8_t)(word >> 8);
    dest[2] = (uint8_t)(word >> 16);
    dest[3] = (uint8_t)(word >> 24);
}

bool encodeIntelRenderSurface(const struct IntelRenderSurface* surface, uint8_t state[64])
{
    if (!surface || !state || !surface->width || surface->width > 16384 ||
        !surface->height || surface->height > 16384 || surface->pitch > (1U << 18) ||
        !surface->mocs_index || surface->mocs_index > 63) {
        return false;
    }

    uint32_t format, element_size;
    switch (surface->format) {
        case INTEL_RENDER_RGB565:
            format = 256; /* B5G6R5_UNORM */
            element_size = 2;
            break;
        case INTEL_RENDER_BGRA8:
            format = 192; /* B8G8R8A8_UNORM */
            element_size = 4;
            break;
        case INTEL_RENDER_RGBA8:
            format = 199; /* R8G8B8A8_UNORM */
            element_size = 4;
            break;
        default:
            return false;
    }

    /* No arrays, mipmaps, filtering or auxiliary storage. A linear render
     * target needs element-aligned rows and base address. The caller supplies
     * the unextended, low-half GPU VA used in the context's page tables. */
    const uint64_t address_limit = UINT64_C(1) << 47;
    uint64_t size = (uint64_t)surface->pitch * surface->height;
    if (surface->pitch < surface->width * element_size || (surface->pitch & (element_size - 1)) ||
        (surface->gpu_address & (element_size - 1)) || surface->gpu_address >= address_limit ||
        size > surface->allocation_size || size > address_limit - surface->gpu_address) {
        return false;
    }

    for (unsigned i = 0; i < 64; ++i) {
        state[i] = 0;
    }

    /* SURFTYPE_2D, linear, HALIGN_4 and VALIGN_4, with array overfetch off.
     * QPitch is in groups of four rows; dimensions and pitch are minus one. */
    storeWord(state, (1U << 29) | (format << 18) | (1U << 16) | (1U << 14));
    storeWord(state + 4, (surface->mocs_index << 25) | ((surface->height + 3) / 4));
    storeWord(state + 8, ((surface->height - 1) << 16) | (surface->width - 1));
    storeWord(state + 12, surface->pitch - 1);
    storeWord(state + 20, 1U << 8); /* No mip tail within the single LOD. */
    storeWord(state + 28, (4U << 25) | (5U << 22) | (6U << 19) | (7U << 16));
    storeWord(state + 32, (uint32_t)surface->gpu_address);
    storeWord(state + 36, (uint32_t)(surface->gpu_address >> 32));
    return true;
}
