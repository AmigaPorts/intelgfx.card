/* SPDX-License-Identifier: MPL-2.0 */
#include "mip_layout.h"

/* Kaby Lake Memory Views, volume 5, "2D Surfaces", LOD offset computation for
 * TR_MODE == TR_NONE. RGBA8 single-slice textures use HALIGN_4, VALIGN_4. */
bool intelMipLayout(unsigned width, unsigned height, unsigned levels, struct IntelMipLayout* result)
{
    if (!result || !width || width > 16384 || !height || height > 16384 ||
        !levels || levels > 15) {
        return false;
    }

    struct IntelMipLayout layout = {.levels = levels};
    unsigned x = 0, y = 0, columns = 0;
    for (unsigned i = 0; i < levels; ++i) {
        layout.level[i] = (struct IntelMip){x, y, width, height};
        unsigned aw = (width + 3) & ~3U;
        unsigned ah = (height + 3) & ~3U;
        if (x + aw > columns) {
            columns = x + aw;
        }
        if (y + ah > layout.rows) {
            layout.rows = y + ah;
        }
        if (i + 1 == levels) {
            break;
        }
        if (width == 1 && height == 1) {
            return false;
        }
        if (i == 1) {
            x += aw;
        } else {
            y += ah;
        }
        if (width > 1) {
            width /= 2;
        }
        if (height > 1) {
            height /= 2;
        }
    }

    layout.pitch = (4 * columns + 63) & ~63U;
    layout.bytes = layout.rows * layout.pitch + 64;
    *result = layout;
    return true;
}

#include "sampled_image.h"

bool encodeIntelMipImage(const struct IntelRenderSurface* image, unsigned levels, uint8_t bytes[64])
{
    struct IntelMipLayout layout;
    if (!image || image->format != INTEL_RENDER_RGBA8 ||
        !intelMipLayout(image->width, image->height, levels, &layout) ||
        layout.pitch != image->pitch || layout.bytes > image->allocation_size ||
        image->gpu_address > (UINT64_C(1) << 47) - layout.bytes ||
        !encodeIntelSampledImage(image, bytes)) {
        return false;
    }

    /* QPitch in groups of four rows, view LOD count minus one, no mip tail. */
    unsigned qpitch = layout.rows / 4;
    bytes[4] = (uint8_t)qpitch;
    bytes[5] = (bytes[5] & 0x80) | (qpitch >> 8);
    bytes[20] = levels - 1;
    bytes[21] = levels;
    return true;
}
