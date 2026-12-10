/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum IntelVertexFormat {
    INTEL_VERTEX_FLOAT, INTEL_VERTEX_FLOAT2, INTEL_VERTEX_FLOAT3, INTEL_VERTEX_FLOAT4,
    INTEL_VERTEX_RGBA8_UNORM
};

struct IntelVertexElement {
    uint16_t offset;
    enum IntelVertexFormat format;
};

enum IntelDrawPrimitive {
    INTEL_DRAW_TRIANGLES,
    INTEL_DRAW_RECTANGLES
};

struct IntelVertexDraw {
    uint64_t address;
    uint32_t size, first, count;
    uint16_t stride;
    uint8_t mocs_index;
    enum IntelDrawPrimitive primitive;
    const struct IntelVertexElement* elements;
    unsigned element_count;
    /* Half-open drawing rectangle in the render target's pixel coordinates. */
    unsigned x0, y0, x1, y1;
};

/* Append native VF and 3DPRIMITIVE commands after the caller has bound its
 * pipeline, vertex/fragment programs, render target and viewport. Words
 * returned are in GPU byte order. On failure the destination is unchanged. */
size_t encodeIntelVertexDraw(const struct IntelVertexDraw* draw, uint32_t* words, size_t capacity);
