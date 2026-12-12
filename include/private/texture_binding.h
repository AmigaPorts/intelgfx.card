/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_sampler.h"
#include "sampled_image.h"
#include "render_queue.h"

struct IntelTextureBinding {
    struct IntelRenderSurface image;
    struct IntelSampleState sampler;
    unsigned mapping, levels;
    bool color_image;
};

/* Storage spans in their respective STATE_BASE_ADDRESS heaps. Commands and
 * the trailing binding table use GPU word order. BTI zero is the color
 * attachment, and the linked fragment shader samples BTIs 1..count. */
struct IntelTextureHeap {
    uint8_t* cpu;
    uint32_t offset, capacity;
};

bool encodeIntelTextureBindings(const struct IntelTextureBinding* textures, unsigned count,
    const struct IntelRcsMapping* mappings, unsigned mapping_count, uint8_t mocs,
    uint32_t color_offset, struct IntelTextureHeap surfaces, struct IntelTextureHeap samplers,
    uint32_t commands[4]);
