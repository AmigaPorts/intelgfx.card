/* SPDX-License-Identifier: MPL-2.0 */
#include "sampled_image.h"

bool encodeIntelSampledImage(const struct IntelRenderSurface* image, uint8_t bytes[64])
{
    if (!image || !bytes || !image->height || image->height > 16384) {
        return false;
    }

    /* Intel Gen9 Memory Views, Buffer Padding Requirements. An array of one
     * can fetch up to vertical alignment (four rows). Extend the last row to
     * its horizontal alignment (four texels), then reserve a linear cache line. */
    unsigned element = image->format == INTEL_RENDER_RGB565 ? 2 : 4;
    uint64_t padded_rows = (image->height + 3U) & ~3U;
    uint64_t required = padded_rows * image->pitch +
        ((0U - image->pitch) & (4 * element - 1)) + 64;

    const uint64_t address_limit = UINT64_C(1) << 47;
    if (image->allocation_size < required || required > address_limit ||
        image->gpu_address > address_limit - required || !encodeIntelRenderSurface(image, bytes)) {
        return false;
    }

    bytes[3] |= 0x10; /* Surface Array, one 2D slice. */
    if (image->format == INTEL_RENDER_RGB565) {
        bytes[30] = (bytes[30] & 0xf8) | 1; /* No stored alpha. Sample 1.0. */
    }

    return true;
}
