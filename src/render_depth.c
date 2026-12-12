/* SPDX-License-Identifier: MPL-2.0 */
#include "render_memory.h"
#include "render_depth.h"

static unsigned alignUp(unsigned value, unsigned alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

bool sizeIntelDepthStencil(unsigned width, unsigned height, struct IntelDepthLayout* layout)
{
    if (!layout || !width || width > 4096 || !height || height > 4096) {
        return false;
    }

    /* A single-sample D24X8 Y tile holds 32x32 pixels. A W tile holds
     * 64x64 stencil bytes. The stencil pitch field uses twice the number
     * of bytes in a logical row. */
    unsigned depth_pitch = alignUp(width * 4, 128);
    unsigned stencil_width = alignUp(width, 64);

    *layout = (struct IntelDepthLayout){
        .depth_size = depth_pitch * alignUp(height, 32),
        .stencil_size = stencil_width * alignUp(height, 64),
        .depth_pitch = depth_pitch,
        .stencil_pitch = stencil_width * 2
    };
    return true;
}

static bool fits(struct IntelDepthStorage storage, uint32_t bytes)
{
    const uint64_t limit = UINT64_C(1) << 47;
    return !(storage.address & 4095) && storage.address < limit &&
        bytes <= limit - storage.address && bytes <= storage.size;
}


bool encodeIntelDepthStencil(unsigned width, unsigned height, unsigned mocs_index,
    struct IntelDepthStorage depth, struct IntelDepthStorage stencil, uint32_t* words, size_t count)
{
    struct IntelDepthLayout layout;
    if (!words || count < 21 || !mocs_index || mocs_index > 63 ||
        !sizeIntelDepthStencil(width, height, &layout) ||
        !fits(depth, layout.depth_size) || !fits(stencil, layout.stencil_size)) {
        return false;
    }

    if (depth.address < stencil.address + layout.stencil_size &&
        stencil.address < depth.address + layout.depth_size) {
        return false;
    }

    const uint32_t packets[21] = {
        0x78050006, /* 3DSTATE_DEPTH_BUFFER */
        (1U << 29) | (1U << 28) | (1U << 27) | (3U << 18) | (layout.depth_pitch - 1),
        (uint32_t)depth.address, (uint32_t)(depth.address >> 32),
        ((height - 1) << 18) | ((width - 1) << 4),
        mocs_index << 1, 1U << 26, alignUp(height, 4) >> 2,
        0x78060003, /* 3DSTATE_STENCIL_BUFFER */
        (1U << 31) | (mocs_index << 23) | (layout.stencil_pitch - 1),
        (uint32_t)stencil.address, (uint32_t)(stencil.address >> 32), alignUp(height, 8) >> 2,
        0x78070003, mocs_index << 26, 0, 0, 0, /* Hierarchical depth is disabled. */
        0x78040001, 0, 0 /* No fast-clear metadata. */
    };
    for (unsigned i = 0; i < 21; ++i) {
        words[i] = intelGpuWord(packets[i]);
    }
    return true;
}
