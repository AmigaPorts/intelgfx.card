/* SPDX-License-Identifier: MPL-2.0 */
#include "render_draw.h"
#include "render_memory.h"

/* Kaby Lake PRM, vol. 2a (3DSTATE_* and 3DPRIMITIVE) and vol. 2d
 * (VERTEX_BUFFER_STATE, VERTEX_ELEMENT_STATE). The vertex shader receives
 * the enabled attributes in array order. Missing components become (0,0,0,1).
 */
struct VertexEncoding {
    unsigned code, bytes;
    uint32_t components;
};

static const struct VertexEncoding formats[] = {
    [INTEL_VERTEX_FLOAT]       = {216,  4, 0x12230000},
    [INTEL_VERTEX_FLOAT2]      = {133,  8, 0x11230000},
    [INTEL_VERTEX_FLOAT3]      = { 64, 12, 0x11130000},
    [INTEL_VERTEX_FLOAT4]      = {  0, 16, 0x11110000},
    [INTEL_VERTEX_RGBA8_UNORM] = {199,  4, 0x11110000}
};

size_t encodeIntelVertexDraw(const struct IntelVertexDraw* draw, uint32_t* words, size_t capacity)
{
    if (!draw || !words || !draw->elements || !draw->element_count || draw->element_count > 32 ||
        (unsigned)draw->primitive > INTEL_DRAW_RECTANGLES ||
        !draw->mocs_index || draw->mocs_index > 63 || draw->stride > 4095 ||
        !draw->count || (draw->address & 3) || draw->address >= (UINT64_C(1) << 47) ||
        draw->size > (UINT64_C(1) << 47) - draw->address ||
        draw->x0 >= draw->x1 || draw->y0 >= draw->y1 || draw->x1 > 16384 || draw->y1 > 16384) {
        return 0;
    }

    /* Drawing rectangle (4), topology (2), buffer (5), element header (1),
     * system-value disables (2), strip-cut control (2), primitive (7).
     * Each attribute adds two element words and three instancing words. */
    size_t needed = 23 + 5 * draw->element_count + (draw->index_count ? 5 : 0);
    if (capacity < needed) {
        return 0;
    }
    uint64_t last = (uint64_t)draw->first + draw->count - 1;
    if (last > UINT32_MAX) {
        return 0;
    }
    if (draw->index_count) {
        if (draw->index_width != 1 && draw->index_width != 2 && draw->index_width != 4) return 0;
        uint64_t size = (uint64_t)draw->index_count * draw->index_width;
        if (last >= draw->index_count || size > UINT32_MAX || (draw->index_address & 3) ||
            draw->index_address >= (UINT64_C(1) << 47) || size > (UINT64_C(1) << 47) - draw->index_address) {
            return 0;
        }
        last = draw->maximum_index;
    }
    for (unsigned i = 0; i < draw->element_count; ++i) {
        const struct IntelVertexElement* element = &draw->elements[i];
        if ((unsigned)element->format >= sizeof(formats) / sizeof(formats[0]) || element->offset > 4095 ||
            last * draw->stride + element->offset + formats[element->format].bytes > draw->size) {
            return 0;
        }
    }

    size_t n = 0;
    words[n++] = intelGpuWord(0x79000002); /* 3DSTATE_DRAWING_RECTANGLE */
    words[n++] = intelGpuWord(draw->y0 << 16 | draw->x0);
    words[n++] = intelGpuWord((draw->y1 - 1) << 16 | (draw->x1 - 1));
    words[n++] = 0;
    words[n++] = intelGpuWord(0x784b0000); /* 3DSTATE_VF_TOPOLOGY */
    words[n++] = intelGpuWord(draw->primitive == INTEL_DRAW_TRIANGLES ? 4 : 15);
    words[n++] = intelGpuWord(0x78080003); /* 3DSTATE_VERTEX_BUFFERS */
    words[n++] = intelGpuWord(((uint32_t)draw->mocs_index << 17) | (1U << 14) | draw->stride);
    words[n++] = intelGpuWord((uint32_t)draw->address);
    words[n++] = intelGpuWord(draw->address >> 32);
    words[n++] = intelGpuWord(draw->size);
    words[n++] = intelGpuWord(0x78090000 | (draw->element_count * 2 - 1)); /* 3DSTATE_VERTEX_ELEMENTS */
    for (unsigned i = 0; i < draw->element_count; ++i) {
        const struct IntelVertexElement* element = &draw->elements[i];
        const struct VertexEncoding* format = &formats[element->format];
        words[n++] = intelGpuWord(1U << 25 | format->code << 16 | element->offset);
        words[n++] = intelGpuWord(format->components);
    }
    for (unsigned i = 0; i < draw->element_count; ++i) {
        words[n++] = intelGpuWord(0x78490001); /* 3DSTATE_VF_INSTANCING */
        words[n++] = intelGpuWord(i);
        words[n++] = 0;
    }

    words[n++] = intelGpuWord(0x784a0000); /* 3DSTATE_VF_SGVS */
    words[n++] = 0;
    words[n++] = intelGpuWord(0x780c0000); /* 3DSTATE_VF */
    words[n++] = 0;
    if (draw->index_count) {
        words[n++] = intelGpuWord(0x780a0003); /* 3DSTATE_INDEX_BUFFER */
        words[n++] = intelGpuWord((draw->index_width >> 1) << 8 | (unsigned)draw->mocs_index << 1);
        words[n++] = intelGpuWord((uint32_t)draw->index_address);
        words[n++] = intelGpuWord(draw->index_address >> 32);
        words[n++] = intelGpuWord(draw->index_count * draw->index_width);
    }
    words[n++] = intelGpuWord(0x7b000005); /* 3DPRIMITIVE */
    words[n++] = intelGpuWord(draw->index_count ? 1U << 8 : 0);
    words[n++] = intelGpuWord(draw->count);
    words[n++] = intelGpuWord(draw->first);
    words[n++] = intelGpuWord(1);
    words[n++] = 0;
    words[n++] = 0;
    return n;
}
