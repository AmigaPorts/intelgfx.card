/* SPDX-License-Identifier: MPL-2.0 */
#include "texture_binding.h"
#include "render_memory.h"
#include "mip_layout.h"

static bool sampledView(const struct IntelTextureBinding* binding, uint8_t bytes[64])
{
    if (binding->levels > 1) {
        return encodeIntelMipImage(&binding->image, binding->levels, bytes);
    }
    return encodeIntelSampledImage(&binding->image, bytes);
}

static bool fits(const struct IntelTextureHeap* heap, unsigned bytes, unsigned alignment)
{
    return heap->cpu && !(heap->offset & (alignment - 1U)) &&
        heap->capacity >= bytes && heap->offset <= UINT32_MAX - (bytes - 1);
}

static void storeOffset(uint8_t* bytes, uint32_t offset)
{
    for (unsigned i = 0; i < 4; ++i) {
        bytes[i] = (uint8_t)(offset >> (8 * i));
    }
}

bool encodeIntelTextureBindings(const struct IntelTextureBinding* textures, unsigned count,
    const struct IntelRcsMapping* mappings, unsigned mapping_count, uint8_t mocs,
    uint32_t color_offset, struct IntelTextureHeap surfaces, struct IntelTextureHeap samplers,
    uint32_t commands[4])
{
    if (!textures || !mappings || !commands || !count || count > 16 || (color_offset & 63) ||
        !fits(&surfaces, count * 64 + (count + 1) * 4, 64) || !fits(&samplers, count * 16, 32)) {
        return false;
    }

    /* The binding-table pointer occupies bits 15:5 on Gen9. All sampled
     * views precede the table, at cache-line-aligned offsets. */
    uint32_t table = surfaces.offset + count * 64;
    if (table > 0xffe0 || (color_offset >= surfaces.offset &&
            color_offset <= table + count * 4)) {
        return false;
    }

    uint8_t view[64], sampler[16];
    for (unsigned i = 0; i < count; ++i) {
        const struct IntelTextureBinding* t = &textures[i];
        if (t->mapping >= mapping_count) {
            return false;
        }
        const struct IntelRcsMapping* map = &mappings[t->mapping];
        if (map->writable != t->color_image ||
            (t->color_image && (t->levels != 1 || t->image.format != INTEL_RENDER_RGBA8)) ||
            t->image.mocs_index != mocs || map->bytes < t->image.allocation_size ||
            t->image.gpu_address < map->address ||
            t->image.gpu_address - map->address > map->bytes - t->image.allocation_size ||
            t->sampler.last_level >= (t->levels ? t->levels : 1) || !sampledView(t, view) || !encodeIntelSampleState(&t->sampler, sampler)) {
            return false;
        }
    }

    /* All bindings are immutable for this call. Validate the entire draw
     * first so a bad later unit cannot partly change reusable GPU state. */
    uint8_t* entries = surfaces.cpu + count * 64;
    storeOffset(entries, color_offset);
    for (unsigned i = 0; i < count; ++i) {
        sampledView(&textures[i], surfaces.cpu + i * 64);
        encodeIntelSampleState(&textures[i].sampler, samplers.cpu + i * 16);
        storeOffset(entries + (i + 1) * 4, surfaces.offset + i * 64);
    }

    commands[0] = intelGpuWord(0x782a0000);
    commands[1] = intelGpuWord(table);
    commands[2] = intelGpuWord(0x782f0000);
    commands[3] = intelGpuWord(samplers.offset);
    return true;
}
