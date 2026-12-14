/* SPDX-License-Identifier: MIT */
#include "intel_draw.h"
#include "programmable.h"
#include "render_memory.h"
typedef unsigned int GLenum;
typedef float GLfloat;
#define GL_BOOL                           0x8B56
#define GL_BOOL_VEC2                      0x8B57
#define GL_BOOL_VEC3                      0x8B58
#define GL_BOOL_VEC4                      0x8B59
#define GL_BYTE                           0x1400
#define GL_FIXED                          0x140C
#define GL_FLOAT                          0x1406
#define GL_FLOAT_MAT2                     0x8B5A
#define GL_FLOAT_MAT3                     0x8B5B
#define GL_FLOAT_MAT4                     0x8B5C
#define GL_FLOAT_VEC2                     0x8B50
#define GL_FLOAT_VEC3                     0x8B51
#define GL_FLOAT_VEC4                     0x8B52
#define GL_INT                            0x1404
#define GL_INT_VEC2                       0x8B53
#define GL_INT_VEC3                       0x8B54
#define GL_INT_VEC4                       0x8B55
#define GL_SHORT                          0x1402
#define GL_TRIANGLES                      0x0004
#define GL_TRIANGLE_FAN                   0x0006
#define GL_TRIANGLE_STRIP                 0x0005
#define GL_UNSIGNED_BYTE                  0x1401
#define GL_UNSIGNED_INT                   0x1405
#define GL_UNSIGNED_SHORT                 0x1403
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

static const struct IntelDrawBuffer *findBuffer(const struct IntelDrawInput *input, RTG3DHandle handle)
{
    if (!handle)
        return NULL;
    for (ULONG i = 0; i < input->count; ++i) {
        if (input->buffers[i].handle == handle)
            return &input->buffers[i];
    }
    return NULL;
}

static unsigned componentBytes(GLenum type)
{
    switch (type) {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE:
            return 1;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT:
            return 2;
        case GL_FLOAT:
        case GL_FIXED:
            return 4;
        default:
            return 0;
    }
}

static GLfloat component(const UBYTE *p, GLenum type, BOOL normalized)
{
    if (type == GL_BYTE) {
        int value = (int8_t)*p;
        return normalized ? (value == INT8_MIN ? -1.0f : value / 127.0f) : (GLfloat)value;
    }
    if (type == GL_UNSIGNED_BYTE)
        return normalized ? *p / 255.0f : (GLfloat)*p;
    if (type == GL_SHORT || type == GL_UNSIGNED_SHORT) {
        uint16_t bits;
        __builtin_memcpy(&bits, p, sizeof(bits));
        if (type == GL_UNSIGNED_SHORT)
            return normalized ? bits / 65535.0f : (GLfloat)bits;
        int value = (int16_t)bits;
        return normalized ? (value == INT16_MIN ? -1.0f : value / 32767.0f) : (GLfloat)value;
    }
    // prepareSources has validated the remaining integer format as GL_FIXED.
    int32_t value;
    __builtin_memcpy(&value, p, sizeof(value));
    return value / 65536.0f;
}

static inline uint32_t floatWord(const UBYTE* data)
{
    uint32_t bits;
    __builtin_memcpy(&bits, data, sizeof(bits));
    return intelGpuWord(bits);
}

struct Source {
    const UBYTE *data;
    ULONG stride, last, components, type, width;
    BOOL normalized;
};

static LONG prepareSources(const struct RTG3DDraw *draw, const struct IntelDrawInput *input,
    unsigned mask, struct Source sources[16])
{
    unsigned count = 0;
    for (unsigned location = 0; location < 16; ++location) {
        if (!(mask & (1U << location)))
            continue;
        const struct RTG3DVertexAttrib *attr = NULL;
        for (ULONG i = 0; i < draw->bindings->attribCount; ++i) {
            const struct RTG3DVertexAttrib *candidate = &draw->bindings->attribs[i];
            if (candidate->location == location) {
                if (attr)
                    return RTG3D_INVALID;
                attr = candidate;
            }
        }
        if (!attr || !attr->components || attr->components > 4)
            return RTG3D_INVALID;
        ULONG width = componentBytes(attr->type);
        if (!width)
            return RTG3D_UNSUPPORTED;
        const struct IntelDrawBuffer *buffer = findBuffer(input, attr->buffer);
        ULONG bytes = width * attr->components;
        if (!buffer || !buffer->data || attr->offset > buffer->bytes || bytes > buffer->bytes - attr->offset)
            return RTG3D_INVALID;

        ULONG stride = attr->stride ? attr->stride : bytes;
        sources[count++] = (struct Source){buffer->data + attr->offset, attr->divisor ? 0 : stride,
            (buffer->bytes - attr->offset - bytes) / stride, attr->components, attr->type, width, attr->normalized};
    }
    return count ? RTG3D_OK : RTG3D_UNSUPPORTED;
}

static LONG getIndices(const struct RTG3DDraw *draw, const struct IntelDrawInput *input,
    const UBYTE **indices, unsigned *width)
{
    if (!draw->indexBuffer)
        return (draw->indexOffset || draw->baseVertex) ? RTG3D_INVALID : RTG3D_OK;

    const struct IntelDrawBuffer *buffer = findBuffer(input, draw->indexBuffer);
    if (!buffer || !buffer->data || draw->indexOffset > buffer->bytes)
        return RTG3D_INVALID;
    switch (draw->indexType) {
        case GL_UNSIGNED_BYTE: *width = 1; break;
        case GL_UNSIGNED_SHORT: *width = 2; break;
        case GL_UNSIGNED_INT: *width = 4; break;
        default: return RTG3D_INVALID;
    }

    ULONG elements = (buffer->bytes - draw->indexOffset) / *width;
    if (draw->first > elements || draw->count > elements - draw->first)
        return RTG3D_INVALID;
    *indices = buffer->data + draw->indexOffset + draw->first * *width;
    return RTG3D_OK;
}

static uint32_t elementIndex(const UBYTE *p, unsigned width)
{
    if (width == 1)
        return *p;
    if (width == 2) {
        uint16_t index;
        __builtin_memcpy(&index, p, sizeof(index));
        return index;
    }
    uint32_t index;
    __builtin_memcpy(&index, p, sizeof(index));
    return index;
}

static UWORD clipEdge(int64_t v, UWORD limit)
{
    return v < 0 ? 0 : v > limit ? limit : (UWORD)v;
}

/* Geometry depends on the fetched data and packed attribute layout. Raster,
 * constants and samplers are rebound for every submit. */
enum { MAX_GEOMETRIES = 8 };
struct IntelGeometryEntry {
    struct IntelGeometryEntry *next;
    struct Intel3DVertices *vertices;
    ULONG mask, primitive, first, count, index_type, index_offset, attr_count, bytes;
    LONG base;
    RTG3DHandle elements;
    struct RTG3DVertexAttrib attribs[];
};

static bool equalAttribute(const struct RTG3DVertexAttrib *a, const struct RTG3DVertexAttrib *b)
{
    return a->buffer == b->buffer && a->location == b->location && a->offset == b->offset &&
        a->stride == b->stride && a->components == b->components && a->type == b->type &&
        a->normalized == b->normalized && a->divisor == b->divisor;
}

static struct Intel3DVertices *findGeometry(const struct IntelDrawTarget *target, const struct RTG3DDraw *draw)
{
    if (!target->cache) return NULL;
    for (struct IntelGeometryEntry **link = &target->cache->first; *link; link = &(*link)->next) {
        struct IntelGeometryEntry *e = *link;
        if (e->mask != target->layout->attribute_mask || e->primitive != draw->primitive ||
            e->first != draw->first || e->count != draw->count || e->elements != draw->indexBuffer ||
            e->index_offset != draw->indexOffset || e->base != draw->baseVertex || e->index_type != draw->indexType ||
            e->attr_count != draw->bindings->attribCount) continue;
        ULONG i = 0;
        while (i < e->attr_count && equalAttribute(&e->attribs[i], &draw->bindings->attribs[i])) ++i;
        if (i == e->attr_count) {
            *link = e->next;
            e->next = target->cache->first;
            target->cache->first = e;
            return e->vertices;
        }
    }
    return NULL;
}

static void releaseEntry(struct ExecBase *SysBase, const struct Intel3DInterface *api,
    struct Intel3DContext *ctx, struct IntelGeometryCache *cache, struct IntelGeometryEntry **link)
{
    struct IntelGeometryEntry *e = *link;
    *link = e->next;
    --cache->count;
    cache->bytes -= e->bytes;
    api->deleteVertices(ctx, e->vertices);
    FreeVec(e);
}

void invalidateIntelGeometry(struct ExecBase *SysBase, const struct Intel3DInterface *api,
    struct Intel3DContext *ctx, struct IntelGeometryCache *cache, RTG3DHandle buffer)
{
    struct IntelGeometryEntry **link = &cache->first;
    while (*link) {
        struct IntelGeometryEntry *e = *link;
        bool used = !buffer || buffer == e->elements;
        for (ULONG i = 0; !used && i < e->attr_count; ++i) used = buffer == e->attribs[i].buffer;
        if (used) releaseEntry(SysBase, api, ctx, cache, link);
        else link = &e->next;
    }
}

static void evictGeometry(const struct IntelDrawTarget *target)
{
    struct IntelGeometryEntry **link = &target->cache->first;
    while ((*link)->next) link = &(*link)->next;
    releaseEntry(target->exec, target->api, target->context, target->cache, link);
}

static bool rememberGeometry(const struct IntelDrawTarget *target, const struct RTG3DDraw *draw, struct Intel3DVertices *vertices, ULONG bytes)
{
    if (!target->cache) return false;
    ULONG budget = intelGeometryCacheBudget(target->context);
    if (bytes > budget) return false;
    struct ExecBase *SysBase = target->exec;
    ULONG n = draw->bindings->attribCount;
    struct IntelGeometryEntry *e = AllocVec(sizeof(*e) + n * sizeof(*e->attribs), MEMF_ANY);
    if (!e) return false;
    while (target->cache->count == MAX_GEOMETRIES || bytes > budget - target->cache->bytes) evictGeometry(target);
    *e = (struct IntelGeometryEntry){target->cache->first, vertices, target->layout->attribute_mask,
        draw->primitive, draw->first, draw->count, draw->indexType, draw->indexOffset, n, bytes,
        draw->baseVertex, draw->indexBuffer};
    for (unsigned i = 0; i < n; ++i) e->attribs[i] = draw->bindings->attribs[i];
    target->cache->first = e;
    ++target->cache->count;
    target->cache->bytes += bytes;
    return true;
}

static ULONG sourceVertex(ULONG mode, ULONG row)
{
    ULONG tri = row / 3, corner = row % 3;
    if (mode == GL_TRIANGLE_FAN) return corner == 0 ? 0 : tri + corner;
    if (mode == GL_TRIANGLE_STRIP) return tri + ((tri & 1) && corner < 2 ? 1 - corner : corner);
    return row;
}

static struct IntelStencilFace stencilFace(const struct RTG3DStencilFace* face)
{
    return (struct IntelStencilFace){
        .compare = face->compare, .fail = face->fail, .depth_fail = face->depthFail, .pass = face->pass,
        .reference = face->reference, .compare_mask = face->compareMask, .write_mask = face->writeMask
    };
}

#ifdef INTEL_GPU_DIAGNOSTICS
static LONG drawAllocationFailed(const struct IntelDrawTarget* target, enum IntelDrawAllocation site)
{
    if (target->cache) {
        ++target->cache->failures[site];
    }
    return RTG3D_NO_MEMORY;
}
#else
#define drawAllocationFailed(target, site) RTG3D_NO_MEMORY
#endif

LONG queueIntelCommand(const struct IntelDrawTarget *target, const struct RTG3DDraw *draw,
    const struct IntelDrawInput *input, uint64_t *ticket)
{
    if (!ticket)
        return RTG3D_INVALID;
    *ticket = 0;
    if (!target || !draw || !input || !target->api || !target->context || !target->executable ||
        !target->layout || draw->program != target->program || !draw->raster ||
        draw->raster->size < sizeof(*draw->raster) || !draw->bindings ||
        draw->bindings->size < sizeof(*draw->bindings) || (draw->target ? (!draw->target->colors || draw->target->colorCount != 1 ||
        draw->target->colors[0] != target->color) : target->color != 0) ||
        draw->bindings->attribCount > 16 || (draw->bindings->attribCount && !draw->bindings->attribs) ||
        (input->count && !input->buffers))
        return RTG3D_INVALID;

    const struct RTG3DRasterState *r = draw->raster;
    if ((draw->target && draw->target->depthStencil) || draw->instanceCount != 1 || draw->bindings->storageCount ||
        (r->flags & ~(RTG3D_RASTER_SCISSOR | RTG3D_RASTER_DEPTH_TEST | RTG3D_RASTER_DEPTH_WRITE |
            RTG3D_RASTER_STENCIL | RTG3D_RASTER_BLEND | RTG3D_RASTER_CULL | RTG3D_RASTER_DEPTH_BIAS)) ||
        r->colorWriteMask > 15 || !(r->depthNear >= 0 && r->depthNear <= 1) || !(r->depthFar >= 0 && r->depthFar <= 1) ||
        r->viewport.width > 16384 || r->viewport.height > 16384)
        return RTG3D_UNSUPPORTED;

    bool cull_front = false, cull_back = false;
    if (r->flags & RTG3D_RASTER_CULL) {
        switch (r->cullFace) {
            case 0x0404: cull_front = true; break;      /* GL_FRONT */
            case 0x0405: cull_back = true; break;       /* GL_BACK */
            case 0x0408: cull_front = cull_back = true; break;
            default: return RTG3D_INVALID;
        }
    }

    ULONG count;
    switch (draw->primitive) {
        case GL_TRIANGLES:
            count = draw->count - draw->count % 3;
            break;
        case GL_TRIANGLE_STRIP:
        case GL_TRIANGLE_FAN:
            if (draw->count > UINT32_MAX / 3)
                return drawAllocationFailed(target, INTEL_DRAW_ALLOCATION_RANGE);
            count = draw->count > 2 ? 3 * (draw->count - 2) : 0;
            break;
        default:
            return RTG3D_UNSUPPORTED;
    }

    unsigned slots = target->layout->vertex_element_count;
    if (!slots || slots > 16 || __builtin_popcount(target->layout->attribute_mask) != slots)
        return RTG3D_UNSUPPORTED;
    if (input->sampler_count > 16 || input->sampler_count != target->layout->texture_count || (input->sampler_count && !input->samplers) ||
        (target->layout->uniform_words[0] && !input->uniforms[0]) ||
        (target->layout->uniform_words[1] && !input->uniforms[1]))
        return RTG3D_INVALID;

    struct Intel3DDraw native = {.program = target->executable, .samplers = input->samplers,
        .sampler_count = input->sampler_count, .uniforms = {input->uniforms[0], input->uniforms[1]},
        .uniform_words = {target->layout->uniform_words[0], target->layout->uniform_words[1]},
        .count = count, .x1 = target->width, .y1 = target->height, .flip_y = !target->image};
    if (r->flags & RTG3D_RASTER_SCISSOR) {
        native.x0 = clipEdge(r->scissor.x, target->width);
        native.x1 = clipEdge((int64_t)r->scissor.x + r->scissor.width, target->width);
        UWORD y0 = clipEdge(r->scissor.y, target->height);
        UWORD y1 = clipEdge((int64_t)r->scissor.y + r->scissor.height, target->height);
        native.y0 = target->image ? y0 : target->height - y1;
        native.y1 = target->image ? y1 : target->height - y0;
    }
    /* No command is emitted for incomplete primitives or an empty clip. */
    if (!count || !r->viewport.width || !r->viewport.height || native.x0 >= native.x1 || native.y0 >= native.y1)
        return RTG3D_OK;
    if (count > INT32_MAX / (16 * slots))
        return drawAllocationFailed(target, INTEL_DRAW_ALLOCATION_RANGE);

    struct IntelRasterOptions raster = {
        .tests = {.depth_test = (r->flags & RTG3D_RASTER_DEPTH_TEST) != 0,
            .depth_write = (r->flags & RTG3D_RASTER_DEPTH_WRITE) != 0,
            .stencil_test = (r->flags & RTG3D_RASTER_STENCIL) != 0, .compare = r->depthCompare,
            .front = stencilFace(&r->frontStencil), .back = stencilFace(&r->backStencil)},
        .color_mask = r->colorWriteMask,
        /* Gen9 front winding for this GL lower-left viewport. */
        .front_ccw = (r->frontFace == 0x0901) != !!target->image,
        .cull_front = cull_front, .cull_back = cull_back,
        .depth_near = r->depthNear, .depth_far = r->depthFar
    };

    if (r->flags & RTG3D_RASTER_DEPTH_BIAS) {
        if (r->size < sizeof(struct RTG3DDepthBiasRaster)) {
            return RTG3D_INVALID;
        }

        const struct RTG3DDepthBiasRaster* bias = (const struct RTG3DDepthBiasRaster*)r;
        // The D24 fixed-point depth bias uses half a GL depth unit per
        // hardware constant unit. The slope term already has GL units.
        float constant = bias->units * 2.0f;
        if (!__builtin_isfinite(constant) || !__builtin_isfinite(bias->factor)) {
            return RTG3D_INVALID;
        }

        raster.depth_bias = true;
        raster.depth_offset_constant = constant;
        raster.depth_offset_scale = bias->factor;
    }

    bool viewport = r->viewport.x || r->viewport.y || r->viewport.width != target->width ||
        r->viewport.height != target->height;
    if (viewport) {
        int32_t x0 = clipEdge(r->viewport.x, target->width);
        int32_t x1 = clipEdge((int64_t)r->viewport.x + r->viewport.width, target->width);
        int32_t y0 = target->height - clipEdge((int64_t)r->viewport.y + r->viewport.height, target->height);
        int32_t y1 = target->height - clipEdge(r->viewport.y, target->height);
        if (x0 >= x1 || y0 >= y1) return RTG3D_OK;
        raster.has_viewport = true;
        raster.viewport_x = r->viewport.x;
        raster.viewport_y = r->viewport.y;
        raster.viewport_width = r->viewport.width;
        raster.viewport_height = r->viewport.height;
    }
    bool blending = (r->flags & RTG3D_RASTER_BLEND) != 0;
    if (blending && !encodeIntelBlend(r->blendSrcRGB, r->blendDestRGB, r->blendSrcAlpha,
            r->blendDestAlpha, r->blendEquationRGB, r->blendEquationAlpha, r->blendColor, &raster.blend)) {
        return RTG3D_UNSUPPORTED;
    }

    bool use_raster = viewport || cull_front || cull_back || blending || raster.depth_bias ||
        raster.tests.depth_test || raster.tests.stencil_test ||
        r->colorWriteMask != 15 || r->depthNear != 0 || r->depthFar != 1;
    for (unsigned i = 0; input->mip_modes && i < input->sampler_count; ++i) {
        raster.mip_modes[i] = input->mip_modes[i];
        if (raster.mip_modes[i]) use_raster = true;
    }
    if (raster.tests.depth_test || raster.tests.stencil_test) {
        if (target->image) return RTG3D_UNSUPPORTED;
        uint32_t checked[4];
        if (!encodeIntelDepthState(&raster.tests, checked, 4)) return RTG3D_INVALID;
        if (!prepareIntelDepthTarget(target->context)) return drawAllocationFailed(target, INTEL_DRAW_ALLOCATION_DEPTH);
    }
    native.vertices = findGeometry(target, draw);
    if (native.vertices) {
#ifdef INTEL_GPU_DIAGNOSTICS
        ++target->cache->hits;
#endif
        *ticket = target->image ? queueIntelColorRaster(target->context, target->image, &native, use_raster ? &raster : NULL) :
            use_raster ? queueIntelRaster(target->context, &native, &raster) : target->api->queue(target->context, &native);
        return *ticket ? RTG3D_OK : RTG3D_BUSY;
    }

    struct Source sources[16];
    LONG rc = prepareSources(draw, input, target->layout->attribute_mask, sources);
    if (rc)
        return rc;
    const UBYTE *indices = NULL;
    unsigned index_bytes = 0;
    rc = getIndices(draw, input, &indices, &index_bytes);
    if (rc)
        return rc;
    /* Validate the accessed range before reserving GPU memory. Instanced
     * attributes read checked element zero for this single-instance draw. */
    ULONG used = draw->primitive == GL_TRIANGLES ? count : draw->count;
    ULONG min = 0, max = used - 1;
    if (indices) {
        min = UINT32_MAX;
        max = 0;
        for (ULONG i = 0; i < used; ++i) {
            ULONG index = elementIndex(indices + i * index_bytes, index_bytes);
            if (index < min) min = index;
            if (index > max) max = index;
        }
    }

    int64_t base = indices ? (int64_t)draw->baseVertex : (int64_t)draw->first;
    int64_t low = base + min, high = base + max;
    for (unsigned i = 0; i < slots; ++i) {
        if (sources[i].stride && (low < 0 || high > sources[i].last)) {
            return RTG3D_INVALID;
        }
    }

    /* Keep dense source indices to reuse vertex shader results. Expand
     * sparse indices only when that needs less vertex storage. */
    ULONG index_count = 0, packed_count = count, storage = count * slots * 16;
    ULONG maximum_index = 0;
    if (indices || draw->primitive != GL_TRIANGLES) {
        ULONG delta = max - min;
        unsigned width = delta <= UINT8_MAX ? 1 : delta <= UINT16_MAX ? 2 : 4;
        uint64_t indexed_bytes = ((uint64_t)delta + 1) * slots * 16 + (((uint64_t)width * count + 3) & ~UINT64_C(3));
        if (indexed_bytes <= storage) {
            storage = indexed_bytes;
            packed_count = delta + 1;
            index_count = count;
            maximum_index = delta;
        }
    }

    struct IntelVertexUpload upload;
    while (!allocIntelVertexUpload(target->context, packed_count, slots, index_count, maximum_index, &upload)) {
        if (!target->cache || !target->cache->count) {
#ifdef INTEL_GPU_DIAGNOSTICS
            if (target->cache && storage > target->cache->failedBytes) {
                target->cache->failedBytes = storage;
            }
#endif
            return drawAllocationFailed(target, INTEL_DRAW_ALLOCATION_VERTEX_REGION);
        }
        evictGeometry(target);
    }

    /* The draw owns the reserved upload until it is handed to the queue.
     * Each aligned dword is emitted in the GPU's native byte order. */
    volatile uint32_t* output = upload.words;
    for (ULONG row = 0; row < packed_count; ++row) {
        ULONG index;
        if (index_count) {
            index = (ULONG)low + row;
        } else {
            ULONG vertex = sourceVertex(draw->primitive, row);
            index = (ULONG)base + (indices ? elementIndex(indices + vertex * index_bytes, index_bytes) : vertex);
        }

        for (unsigned i = 0; i < slots; ++i) {
            const struct Source* source = &sources[i];
            const UBYTE* data = source->data + index * source->stride;
            if (source->type == GL_FLOAT) {
                // The GPU already consumes IEEE binary32. Preserve the bits,
                // including signed zero, even for packed, unaligned arrays.
                *output++ = floatWord(data);
                *output++ = source->components >= 2 ? floatWord(data + 4) : 0;
                *output++ = source->components >= 3 ? floatWord(data + 8) : 0;
                *output++ = source->components == 4 ? floatWord(data + 12) : intelGpuWord(0x3f800000);
                continue;
            }

            for (unsigned j = 0; j < 4; ++j) {
                union { GLfloat value; uint32_t bits; } word = {
                    .value = j < source->components ? component(data + j * source->width, source->type,
                        source->normalized) : (j == 3)
                };
                *output++ = intelGpuWord(word.bits);
            }
        }
    }

    unsigned indices_per_word = sizeof(uint32_t) / upload.index_width;
    for (ULONG i = 0; i < index_count; i += indices_per_word) {
        uint32_t word = 0;
        for (unsigned j = 0; j < indices_per_word && j < index_count - i; ++j) {
            ULONG vertex = sourceVertex(draw->primitive, i + j);
            ULONG index = (indices ? elementIndex(indices + vertex * index_bytes, index_bytes) : vertex) - min;
            word |= index << (8 * upload.index_width * j);
        }
        *output++ = intelGpuWord(word);
    }
    if (!publishIntelVertexUpload(target->context, &upload)) {
        return drawAllocationFailed(target, INTEL_DRAW_ALLOCATION_VERTEX_REGION);
    }
    native.vertices = upload.vertices;

#ifdef INTEL_GPU_DIAGNOSTICS
    if (target->cache) {
        ++target->cache->uploads;
        if (storage > target->cache->largest) {
            target->cache->largest = storage;
        }
    }
#endif
    *ticket = target->image ? queueIntelColorRaster(target->context, target->image, &native, use_raster ? &raster : NULL) :
            use_raster ? queueIntelRaster(target->context, &native, &raster) : target->api->queue(target->context, &native);
    if (!*ticket || !rememberGeometry(target, draw, native.vertices, storage)) {
        target->api->deleteVertices(target->context, native.vertices);
    }
    return *ticket ? RTG3D_OK : RTG3D_BUSY;
}

static BOOL uniformShape(ULONG type, ULONG *rows, ULONG *columns, BOOL *boolean)
{
    *columns = 1;
    *boolean = type == GL_BOOL || (type >= GL_BOOL_VEC2 && type <= GL_BOOL_VEC4);
    switch (type) {
        case GL_BOOL: case GL_INT: case GL_FLOAT: *rows = 1; break;
        case GL_BOOL_VEC2: case GL_INT_VEC2: case GL_FLOAT_VEC2: *rows = 2; break;
        case GL_BOOL_VEC3: case GL_INT_VEC3: case GL_FLOAT_VEC3: *rows = 3; break;
        case GL_BOOL_VEC4: case GL_INT_VEC4: case GL_FLOAT_VEC4: *rows = 4; break;
        case GL_FLOAT_MAT2: *rows = *columns = 2; break;
        case GL_FLOAT_MAT3: *rows = *columns = 3; break;
        case GL_FLOAT_MAT4: *rows = *columns = 4; break;
        default: return FALSE;
    }
    return TRUE;
}

LONG packIntelDrawUniforms(const struct IntelProgramReflection *reflection, const struct IntelLinkedColor *layout,
    const struct RTG3DBindings *bindings, ULONG *stage[2])
{
    if (!reflection || !layout || !bindings || (bindings->uniformCount && !bindings->uniforms))
        return RTG3D_INVALID;
    for (unsigned s = 0; s < 2; ++s) {
        if (layout->uniform_words[s] && !stage[s])
            return RTG3D_INVALID;
        if (layout->uniform_words[s])
            for (unsigned j = 0; j < layout->uniform_words[s]; ++j) stage[s][j] = 0;
    }
    ULONG next_record = 0;
    ULONG skipped_end = 0;

    for (ULONG i = 0; i < bindings->uniformCount; ++i) {
        const struct RTG3DUniform *v = &bindings->uniforms[i];
        if (!v->values || v->location < 0 || !v->elements)
            return RTG3D_INVALID;

        ULONG location = (ULONG)v->location;
        if (location < skipped_end) {
            next_record = 0;
            skipped_end = 0;
        }

        struct IntelProgramSymbol symbol;
        ULONG e = 0;
        for (;;) {
            if (!getIntelProgramSymbol(reflection, next_record++, &symbol))
                return RTG3D_INVALID;
            if (symbol.kind == INTEL_PROGRAM_ATTRIBUTE)
                continue;

            // Reflection validates these ranges as 16-bit locations. A later
            // lookup can skip this prefix only if none of its ranges can match.
            ULONG end = symbol.location + symbol.array_size;
            if (end > skipped_end)
                skipped_end = end;
            if (location >= symbol.location && location < end) {
                e = location - symbol.location;
                break;
            }
        }
        if (symbol.kind == INTEL_PROGRAM_SAMPLER) {
            if (v->elements > symbol.array_size - e || v->elements > UINT32_MAX / 4 || v->byteCount != 4 * v->elements)
                return RTG3D_INVALID;
            continue;
        }
        ULONG rows, cols;
        BOOL boolean;
        if (!uniformShape(symbol.type, &rows, &cols, &boolean) || v->elements > symbol.array_size - e ||
            v->elements > UINT32_MAX / (4 * rows * cols) || v->byteCount != v->elements * 4 * rows * cols)
            return RTG3D_INVALID;
        for (unsigned s = 0; s < 2; ++s) {
            ULONG off = symbol.placement[s];
            if (off == UINT32_MAX)
                continue;
            if (off & 15 || off/4 > layout->uniform_words[s] ||
                e + v->elements > (layout->uniform_words[s] - off/4) / (4*cols))
                return RTG3D_INVALID;
            ULONG *dst = stage[s] + off/4 + e * 4 * cols;
            const UBYTE *src = v->values;
            for (ULONG col = 0; col < v->elements * cols; ++col) {
                for (ULONG row = 0; row < rows; ++row) {
                    ULONG w;
                    __builtin_memcpy(&w, src, sizeof(w));
                    src += sizeof(w);
                    dst[col*4 + row] = boolean ? (w ? UINT32_MAX : 0) : w;
                }
            }
        }
    }
    return RTG3D_OK;
}
