/* SPDX-License-Identifier: MPL-2.0 */
#include "render_fill.h"
#include "render_color_kernels.h"
#include "render_memory.h"

const struct IntelLinkedColor* intelRcsColorProgram(void)
{
    static const struct IntelLinkedColor program = {
        .vs = {vs, sizeof(vs), 2}, .ps8 = {ps8, sizeof(ps8), 4}, .ps16 = {ps16, sizeof(ps16), 6},
        .vs_read_length = 1, .vue_slots = 3, .first_pair = 1, .input_count = 1,
        .barycentric_modes = 1, .vector_mask = true
    };
    return &program;
}

bool intelRcsFillColor(enum IntelRenderFormat format, uint32_t pen, uint32_t* rgba)
{
    if (!rgba) {
        return false;
    }

    switch (format) {
        case INTEL_RENDER_RGB565: {
            unsigned pixel = __builtin_bswap16((uint16_t)pen);
            unsigned r = pixel >> 11;
            unsigned g = (pixel >> 5) & 63;
            unsigned b = pixel & 31;
            r = (r << 3) | (r >> 2);
            g = (g << 2) | (g >> 4);
            b = (b << 3) | (b >> 2);
            *rgba = 0xff000000U | (b << 16) | (g << 8) | r;
            return true;
        }
        case INTEL_RENDER_BGRA8:
            *rgba = (pen >> 8) | (pen << 24);
            return true;
        case INTEL_RENDER_RGBA8:
            *rgba = __builtin_bswap32(pen);
            return true;
        default:
            return false;
    }
}

bool submitIntelRcsFill(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs,
    const struct IntelOffscreenBatch* buffers, const struct IntelRcsRegion* vertex_upload,
    const struct IntelRenderSurface* target, unsigned x, unsigned y, unsigned width, unsigned height,
    uint32_t pen, const struct IntelUrbLimits* limits)
{
    enum { STRIDE = 20, TOTAL = 3 * STRIDE };
    uint32_t color;
    if (!queue || queue->blitter || !queue->pinned || !queue->enabled || queue->pending || queue->initial_state != INTEL_CONTEXT_SAVED ||
        !queue->mappings || !regs || !buffers || buffers->vertices >= queue->mapping_count ||
        !target || !limits || !vertex_upload || !vertex_upload->cpu || ((uintptr_t)vertex_upload->cpu & 3) ||
        vertex_upload->bytes < TOTAL || !width || !height || x >= target->width || y >= target->height ||
        width > target->width - x || height > target->height - y || !intelRcsFillColor(target->format, pen, &color)) {
        return false;
    }

    const struct IntelRcsMapping* map = &queue->mappings[buffers->vertices];
    if (map->writable || map->physical != vertex_upload->physical || map->bytes < TOTAL ||
        buffers->vertices == buffers->batch || buffers->vertices == queue->state_mapping ||
        buffers->vertices == buffers->sync || buffers->vertices == buffers->target) {
        return false;
    }

    /* A clipped full-viewport triangle avoids a shared diagonal between
     * primitives. The hardware scissor selects exactly the requested pixels. */
    volatile uint32_t* out = vertex_upload->cpu;
    for (unsigned i = 0; i < 3; ++i) {
        *out++ = intelGpuWord(i == 1 ? 0x40400000U : 0xbf800000U);
        *out++ = intelGpuWord(i == 2 ? 0x40400000U : 0xbf800000U);
        *out++ = 0;
        *out++ = intelGpuWord(0x3f800000U);
        *out++ = intelGpuWord(color);
    }

    static const struct IntelVertexElement attr[] = {{0, INTEL_VERTEX_FLOAT4}, {16, INTEL_VERTEX_RGBA8_UNORM}};
    const struct IntelVertexDraw draw = {
        .address = map->address, .size = TOTAL, .count = 3, .stride = STRIDE,
        .mocs_index = limits->mocs_index, .elements = attr, .element_count = 2,
        .x0 = x, .y0 = y, .x1 = x + width, .y1 = y + height
    };
    return submitIntelOffscreenDraw(queue, regs, buffers, target, &draw, intelRcsColorProgram(), limits, false);
}
