/* SPDX-License-Identifier: MPL-2.0 */
#include "render_drawable.h"
#include "mip_layout.h"

bool describeIntelDrawable(uintptr_t board_cpu, uint64_t board_physical, uint32_t board_bytes,
    uintptr_t memory, uint32_t pitch, unsigned width, unsigned height, enum IntelRenderFormat format,
    unsigned mocs, uint64_t ppgtt_page, struct IntelRcsMapping* mapping, struct IntelRenderSurface* target)
{
    const uint64_t physical_limit = UINT64_C(1) << 39;
    const uint64_t virtual_limit = UINT64_C(1) << 47;
    if (!board_cpu || !board_bytes || !mapping || !target ||
        ((board_cpu | board_physical | board_bytes | ppgtt_page) & 4095) ||
        board_bytes - 1 > UINTPTR_MAX - board_cpu ||
        board_physical > physical_limit - board_bytes || memory < board_cpu ||
        memory - board_cpu >= board_bytes || !pitch || !width || !height) {
        return false;
    }

    /* Use half-open byte bounds. Include the pitch padding so a legal
     * raster operation cannot fetch beyond its hardware description. */
    uint32_t offset = (uint32_t)(memory - board_cpu);
    uint64_t bytes = (uint64_t)pitch * height;
    if (bytes > board_bytes - offset) {
        return false;
    }
    uint32_t page = offset & ~4095U;
    uint32_t skip = offset - page;
    uint64_t size = (skip + bytes + 4095) & ~UINT64_C(4095);
    if (size > board_bytes - page || ppgtt_page > virtual_limit - size) {
        return false;
    }

    struct IntelRenderSurface surface = {ppgtt_page + skip, bytes, width, height, pitch, format, mocs};
    uint8_t descriptor[64];
    if (!encodeIntelRenderSurface(&surface, descriptor)) {
        return false;
    }

    *target = surface;
    *mapping = (struct IntelRcsMapping){ppgtt_page, board_physical + page, (uint32_t)size, true};
    return true;
}

bool initIntelP96Aperture(struct IntelP96Aperture* a, uintptr_t cpu, uint64_t physical, uint32_t bytes,
    uint64_t address, uint32_t reserved, uint32_t reserved_bytes)
{
    if (!a || !cpu || !bytes || !reserved_bytes || reserved >= bytes ||
        reserved_bytes > bytes - reserved || reserved_bytes == bytes ||
        ((cpu | physical | address | bytes | reserved | reserved_bytes) & 4095) ||
        bytes - 1 > UINTPTR_MAX - cpu || physical > (UINT64_C(1) << 39) - bytes ||
        address > (UINT64_C(1) << 47) - bytes) {
        return false;
    }

    struct IntelP96Aperture space = {.cpu = cpu, .physical = physical, .address = address, .bytes = bytes};
    if (reserved) {
        space.pixels[space.count++] = (struct IntelRcsMapping){address, physical, reserved, true};
    }
    uint32_t end = reserved + reserved_bytes;
    if (end < bytes) {
        space.pixels[space.count++] = (struct IntelRcsMapping){address + end, physical + end, bytes - end, true};
    }
    *a = space;
    return true;
}

int bindIntelP96Drawable(const struct IntelP96Aperture* a, uintptr_t memory, uint32_t pitch,
    unsigned width, unsigned height, enum IntelRenderFormat format, unsigned mocs, struct IntelRenderSurface* target)
{
    if (!a || !target || memory < a->cpu || memory - a->cpu >= a->bytes) {
        return -1;
    }

    uint32_t offset = (uint32_t)(memory - a->cpu) & ~4095U;
    struct IntelRcsMapping mapping;
    struct IntelRenderSurface surface;
    if (!describeIntelDrawable(a->cpu, a->physical, a->bytes, memory, pitch, width, height, format, mocs,
            a->address + offset, &mapping, &surface)) {
        return -1;
    }

    for (unsigned i = 0; i < a->count; ++i) {
        const struct IntelRcsMapping* span = &a->pixels[i];
        if (mapping.address >= span->address && mapping.bytes <= span->bytes &&
            mapping.address - span->address <= span->bytes - mapping.bytes) {
            *target = surface;
            return (int)i;
        }
    }
    return -1;
}

int bindIntelP96Image(const struct IntelP96Aperture* aperture, uintptr_t memory, uint32_t bytes,
    unsigned width, unsigned height, unsigned levels, unsigned mocs, struct IntelRenderSurface* image)
{
    struct IntelMipLayout layout;
    if (!image || (memory & 63) || !intelMipLayout(width, height, levels, &layout) || bytes < layout.bytes) {
        return -1;
    }

    struct IntelRenderSurface surface;
    int index = bindIntelP96Drawable(aperture, memory, layout.pitch, width, height,
        INTEL_RENDER_RGBA8, mocs, &surface);
    if (index < 0) {
        return -1;
    }

    const struct IntelRcsMapping* map = &aperture->pixels[index];
    if (layout.bytes > map->bytes || surface.gpu_address - map->address > map->bytes - layout.bytes) {
        return -1;
    }

    surface.allocation_size = layout.bytes;
    *image = surface;
    return index;
}
