/* SPDX-License-Identifier: MPL-2.0 */
#include "rtg_program.h"
#include "intel_draw.h"
#include "programmable.h"
#include "mip_layout.h"
#include <boardinfo.h>
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/exec.h>

struct RTGProgram {
    struct RTGProgram *next;
    RTG3DHandle handle;
    struct Intel3DProgram *native;
    UBYTE *binary;
    struct IntelLinkedColor layout;
    struct IntelProgramReflection reflection;
    UWORD sampler_first;
    UWORD sampler_end;
    ULONG *uniforms[2];
};

struct RTGBuffer {
    struct RTGBuffer *next;
    RTG3DHandle handle;
    ULONG bytes, width, height;
    struct Intel3DImage *image;
    struct IntelMipLayout* layout;
    UWORD defined;
    bool named;
    ULONG lastUse;
    UBYTE data[];
};

static struct RTGProgram *programByHandle(struct RTGShaderContext *ctx, RTG3DHandle handle)
{
    for (struct RTGProgram *p = ctx->programs; p; p = p->next) {
        if (p->handle == handle) return p;
    }
    return NULL;
}

static struct RTGBuffer *bufferByHandle(struct RTGShaderContext *ctx, RTG3DHandle handle)
{
    for (struct RTGBuffer *b = ctx->buffers; b; b = b->next) {
        if (b->handle == handle) return b;
    }
    return NULL;
}

static void freeProgram(struct RTGShaderContext *ctx, struct RTGProgram *p)
{
    struct ExecBase *SysBase = ctx->exec;

    if (p->native) ctx->api->deleteProgram(ctx->native, p->native);
    FreeVec(p->uniforms[0]);
    FreeVec(p->uniforms[1]);
    FreeVec(p->binary);
    FreeVec(p);
}

LONG intelRTGCreateProgram(struct RTGShaderContext *ctx, const struct RTG3DProgramInfo *info,
    RTG3DHandle *handle)
{
    if (!ctx || !handle) return RTG3D_INVALID;
    *handle = 0;
    struct ExecBase *SysBase = ctx->exec;
    if (ctx->serial == UINT32_MAX) return RTG3D_NO_MEMORY;

    struct RTGProgram *p = AllocVec(sizeof(*p), MEMF_ANY | MEMF_CLEAR);
    if (!p) return RTG3D_NO_MEMORY;
    ULONG bytes = 0;
    LONG rc = intelRTGCompile(ctx, info, &p->binary, &bytes);
    if (rc != RTG3D_OK) goto fail;

    rc = RTG3D_INVALID;
    if (!readIntelReflectedProgram(p->binary, bytes, &p->layout, &p->reflection)) goto fail;

    // Sampler slots are fixed at link time. Keep their record range so a
    // textured draw only visits the relevant part of the reflection table.
    p->sampler_first = p->reflection.count;
    if (p->layout.texture_count) {
        for (unsigned i = 0; i < p->reflection.count; ++i) {
            struct IntelProgramSymbol s;
            getIntelProgramSymbol(&p->reflection, i, &s);
            if (s.kind == INTEL_PROGRAM_SAMPLER && s.placement[1] != UINT32_MAX) {
                if (i < p->sampler_first) {
                    p->sampler_first = i;
                }
                p->sampler_end = i + 1;
            }
        }
    }

    rc = RTG3D_NO_MEMORY;
    for (unsigned s = 0; s < 2; ++s) {
        if (p->layout.uniform_words[s]) {
            p->uniforms[s] = AllocVec(sizeof(ULONG) * p->layout.uniform_words[s], MEMF_ANY);
            if (!p->uniforms[s]) goto fail;
        }
    }

    p->native = ctx->api->createProgram(ctx->native, p->binary, bytes);
    if (!p->native) goto fail;
    p->next = ctx->programs;
    p->handle = ++ctx->serial;
    ctx->programs = p;
    *handle = p->handle;
    return RTG3D_OK;
fail:
    freeProgram(ctx, p);
    return rc;
}

VOID intelRTGDeleteProgram(struct RTGShaderContext *ctx, RTG3DHandle handle)
{
    for (struct RTGProgram **link = &ctx->programs; *link; link = &(*link)->next) {
        struct RTGProgram *p = *link;
        if (p->handle == handle) {
            *link = p->next;
            freeProgram(ctx, p);
            return;
        }
    }
}

LONG intelRTGReflect(struct RTGShaderContext *ctx, RTG3DHandle handle, ULONG interface, ULONG index,
    char *name, ULONG bytes, struct RTG3DReflection *result)
{
    struct RTGProgram *p = programByHandle(ctx, handle);
    if (!p || !result || result->size < sizeof(*result) || !name) return RTG3D_INVALID;
    if (interface != RTG3D_ATTRIB && interface != RTG3D_UNIFORM) return RTG3D_UNSUPPORTED;

    for (ULONG i = 0; i < p->reflection.count; ++i) {
        struct IntelProgramSymbol s;
        if (!getIntelProgramSymbol(&p->reflection, i, &s)) return RTG3D_INVALID;
        if ((s.kind == INTEL_PROGRAM_ATTRIBUTE) != (interface == RTG3D_ATTRIB)) continue;
        if (index--) continue;
        ULONG n = 0;
        while (s.name[n]) ++n;
        if (bytes <= n) return RTG3D_NO_MEMORY;
        struct ExecBase *SysBase = ctx->exec;
        CopyMem((APTR)s.name, name, n + 1);
        result->location = s.location;
        result->type = s.type;
        result->elements = s.array_size;
        return RTG3D_OK;
    }
    return RTG3D_INVALID;
}

LONG intelRTGCreateBuffer(struct RTGShaderContext *ctx, const struct RTG3DResourceInfo *info,
    RTG3DHandle *handle)
{
    if (!info || info->size < sizeof(*info) || !handle) return RTG3D_INVALID;
    *handle = 0;
    BOOL image = info->kind == RTG3D_IMAGE;
    struct IntelMipLayout layout;
    ULONG allocation = info->byteSize;
    if (image) {
        if (info->format != 0x8058) return RTG3D_UNSUPPORTED; /* RGBA8 */
        if (info->width > 4096 || info->height > 4096 ||
            !intelMipLayout(info->width, info->height, info->levels, &layout)) return RTG3D_INVALID;
        allocation = layout.bytes + sizeof(layout);
    } else if (info->kind != RTG3D_BUFFER) {
        return RTG3D_UNSUPPORTED;
    }
    if (ctx->serial == UINT32_MAX || allocation > INT32_MAX - sizeof(struct RTGBuffer)) return RTG3D_NO_MEMORY;
    struct ExecBase *SysBase = ctx->exec;
    struct RTGBuffer *b = AllocVec(sizeof(*b) + allocation, image ? MEMF_ANY | MEMF_CLEAR : MEMF_ANY);
    if (!b) return RTG3D_NO_MEMORY;
    b->bytes = info->byteSize;
    b->width = image ? info->width : 0;
    b->height = image ? info->height : 0;
    b->image = NULL;
    b->defined = 0;
    b->named = false;
    b->lastUse = 0;
    b->layout = image ? (struct IntelMipLayout*)(b->data + layout.bytes) : NULL;
    if (image) *b->layout = layout;
    b->handle = ++ctx->serial;
    b->next = ctx->buffers;
    ctx->buffers = b;
    *handle = b->handle;
    return RTG3D_OK;
}

VOID intelRTGDeleteBuffer(struct RTGShaderContext *ctx, RTG3DHandle handle)
{
    struct ExecBase *SysBase = ctx->exec;
    for (struct RTGBuffer **link = &ctx->buffers; *link; link = &(*link)->next) {
        struct RTGBuffer *b = *link;
        if (b->handle == handle) {
            *link = b->next;
            if (!b->width) invalidateIntelGeometry(ctx->exec, ctx->api, ctx->native, &ctx->geometry, handle);
            if (b->image) ctx->api->deleteImage(ctx->native, b->image);
            FreeVec(b);
            return;
        }
    }
}

LONG intelRTGTransferBuffer(struct RTGShaderContext *ctx, const struct RTG3DTransfer *info, BOOL upload)
{
    if (!info || info->size < sizeof(*info) || (!info->data && info->byteCount)) return RTG3D_INVALID;
    struct RTGBuffer *b = bufferByHandle(ctx, info->resource);
    if (!b) return RTG3D_INVALID;
    if (b->width) {
        if (info->level >= b->layout->levels || info->offset) return RTG3D_INVALID;
        const struct IntelMip* level = &b->layout->level[info->level];
        if (!info->data || !info->width || !info->height || info->x >= level->width || info->y >= level->height ||
            info->width > level->width - info->x || info->height > level->height - info->y ||
            (!upload && !(b->defined & (1U << info->level)))) {
            return RTG3D_INVALID;
        }
        ULONG row = 4U * info->width;
        if (info->rowBytes < row || info->byteCount < row ||
            info->height - 1 > (info->byteCount - row) / info->rowBytes) {
            return RTG3D_INVALID;
        }

        /* A full replacement can retire the old generation asynchronously.
         * A partial write into an attachment must preserve all pixels outside
         * its rectangle, including pixels written by previously queued draws. */
        bool replace = upload && info->width == level->width && info->height == level->height;
        UBYTE* base = b->data;
        if (b->named && !replace) {
            const struct RenderInfo* surface = intelColorImageSurface(ctx->native, b->image);
            if (!surface || !ctx->api->finish(ctx->native)) return RTG3D_BUSY;
            base = surface->Memory;
        }

        base += (level->y + info->y) * b->layout->pitch + 4U * (level->x + info->x);
        struct ExecBase* SysBase = ctx->exec;
        for (ULONG i = 0; i < info->height; ++i) {
            UBYTE* pixels = base + i * b->layout->pitch;
            UBYTE* transferred = (UBYTE*)info->data + i * info->rowBytes;
            if (upload) CopyMem(transferred, pixels, row);
            else CopyMem(pixels, transferred, row);
        }

        if (upload) {
            b->defined |= 1U << info->level;
            if (b->image && (!b->named || replace)) {
                ctx->api->deleteImage(ctx->native, b->image);
                b->image = NULL;
                b->named = false;
            }
        }
        return RTG3D_OK;
    }
    if (info->offset > b->bytes || info->byteCount > b->bytes - info->offset) return RTG3D_INVALID;
    if (info->byteCount) {
        struct ExecBase *SysBase = ctx->exec;
        APTR ptr = b->data + info->offset;
        if (upload) {
            invalidateIntelGeometry(ctx->exec, ctx->api, ctx->native, &ctx->geometry, b->handle);
            CopyMem(info->data, ptr, info->byteCount);
        }
        else CopyMem(ptr, info->data, info->byteCount);
    }
    return RTG3D_OK;
}

static BOOL samplerWrap(ULONG mode, UBYTE *wrap)
{
    switch (mode) {
    case 0x2901: *wrap = INTEL_3D_REPEAT; return TRUE;
    case 0x8370: *wrap = INTEL_3D_MIRROR; return TRUE;
    case 0x812f: *wrap = INTEL_3D_CLAMP; return TRUE;
    default: return FALSE;
    }
}

/* Preserve all current bindings while installing another sampled image.
 * Each evicted image can be recreated from its shadow. Queued work holds
 * its own native generation until its fence retires. */
static bool evictTexture(struct RTGShaderContext* ctx, const struct RTG3DBindings* bind, bool use_arena)
{
    struct RTGBuffer* oldest = NULL;
    for (struct RTGBuffer* b = ctx->buffers; b; b = b->next) {
        if (!b->image || b->named || (!use_arena && intelImageInTexelArena(b->image))) {
            continue;
        }
        bool bound = false;
        for (ULONG i = 0; i < bind->textureCount; ++i) {
            if (bind->textures[i].image == b->handle) {
                bound = true;
                break;
            }
        }
        if (!bound && (!oldest || (ULONG)(ctx->age - b->lastUse) > (ULONG)(ctx->age - oldest->lastUse))) {
            oldest = b;
        }
    }
    if (!oldest) return false;
    ctx->api->deleteImage(ctx->native, oldest->image);
    oldest->image = NULL;
#ifdef INTEL_GPU_DIAGNOSTICS
    ++ctx->textureEvictions;
#endif
    return true;
}

/* Uniforms select logical GLES texture units. The compiler chooses which
 * Gen9 sampler table entry consumes each element of a sampler array. */
static LONG lookupSamplers(struct RTGShaderContext *ctx, const struct RTGProgram *p,
    const struct RTG3DBindings *bind, struct Intel3DSampler smp[16], uint8_t mip_modes[16])
{
    unsigned present = 0;
    for (ULONG i = p->sampler_first; i < p->sampler_end; ++i) {
        struct IntelProgramSymbol s;
        if (!getIntelProgramSymbol(&p->reflection, i, &s)) return RTG3D_INVALID;
        if (s.kind != INTEL_PROGRAM_SAMPLER || s.placement[1] == UINT32_MAX) continue;
        if (s.type != 0x8b5e || s.array_size > 16 || s.placement[1] >= p->layout.texture_count ||
            s.array_size > p->layout.texture_count - s.placement[1]) return RTG3D_UNSUPPORTED;
        for (ULONG e = 0; e < s.array_size; ++e) {
            ULONG unit = 0;
            for (ULONG j = 0; j < bind->uniformCount; ++j) {
                const struct RTG3DUniform *v = &bind->uniforms[j];
                if (v->location < 0 || (ULONG)v->location < s.location || (ULONG)v->location > s.location + e) continue;
                ULONG value = s.location + e - (ULONG)v->location;
                if (value >= v->elements) continue;
                if (!v->values || v->elements > UINT32_MAX / 4 || v->byteCount != v->elements * 4) return RTG3D_INVALID;
                __builtin_memcpy(&unit, (const UBYTE *)v->values + value * 4, sizeof(unit));
            }
            const struct RTG3DTextureBinding *tex = NULL;
            for (ULONG j = 0; j < bind->textureCount; ++j) {
                if (bind->textures[j].unit == unit) {
                    if (tex) return RTG3D_INVALID;
                    tex = &bind->textures[j];
                }
            }
            if (!tex) return RTG3D_INVALID;
            struct RTGBuffer *b = bufferByHandle(ctx, tex->image);
            if (!b || !b->layout || !(b->defined & 1U)) return RTG3D_INVALID;
            unsigned slot = s.placement[1] + e;
            bool mip = tex->minFilter >= 0x2700 && tex->minFilter <= 0x2703;
            if ((!mip && tex->minFilter != 0x2600 && tex->minFilter != 0x2601) ||
                (tex->magFilter != 0x2600 && tex->magFilter != 0x2601) ||
                !samplerWrap(tex->wrapS, &smp[slot].wrap_s) || !samplerWrap(tex->wrapT, &smp[slot].wrap_t))
                return RTG3D_UNSUPPORTED;
            if (mip && b->defined != (1U << b->layout->levels) - 1) return RTG3D_INVALID;
            if (!b->image) {
                bool use_arena = intelMipImageUsesArena(ctx->native, b->layout);
                do {
                    b->image = uploadIntelMipImage(ctx->native, b->layout, b->data);
                } while (!b->image && evictTexture(ctx, bind, use_arena));
                if (!b->image) {
#ifdef INTEL_GPU_DIAGNOSTICS
                    ++ctx->textureFails;
#endif
                    return RTG3D_NO_MEMORY;
                }
#ifdef INTEL_GPU_DIAGNOSTICS
                if (use_arena && !intelImageInTexelArena(b->image)) {
                    ++ctx->textureArenaFallbacks;
                }
                ctx->textureBytes += b->layout->bytes;
                if (b->layout->bytes > ctx->textureLargest) ctx->textureLargest = b->layout->bytes;
                if (b->layout->levels > 1) ++ctx->mipUploads;
#endif
            }
            b->lastUse = ++ctx->age;
            smp[slot].image = b->image;
            mip_modes[slot] = !mip ? INTEL_MIP_NONE : tex->minFilter < 0x2702 ? INTEL_MIP_NEAREST : INTEL_MIP_LINEAR;
            smp[slot].linear_min = tex->minFilter & 1;
            smp[slot].linear_mag = tex->magFilter == 0x2601;
            present |= 1U << slot;
        }
    }
    return present == (1UL << p->layout.texture_count) - 1 ? RTG3D_OK : RTG3D_UNSUPPORTED;
}

LONG intelRTGColorTarget(struct RTGShaderContext* ctx, const struct RTG3DTarget* target,
    struct Intel3DImage** image, UWORD* width, UWORD* height)
{
    *image = NULL;
    *width = ctx->width;
    *height = ctx->height;
    if (!target) return RTG3D_OK;
    if (target->depthStencil || target->colorCount != 1) return RTG3D_UNSUPPORTED;
    if (!target->colors) return RTG3D_INVALID;
    struct RTGBuffer* b = bufferByHandle(ctx, target->colors[0]);
    if (!b || !b->layout) return RTG3D_INVALID;
    if (b->layout->levels != 1) return RTG3D_UNSUPPORTED;

    if (!b->named) {
        struct Intel3DImage* storage = createIntelColorImage(ctx->native, b->width, b->height, b->data);
        if (!storage) {
#ifdef INTEL_GPU_DIAGNOSTICS
            ++ctx->colorFails;
#endif
            return RTG3D_NO_MEMORY;
        }
        if (b->image) ctx->api->deleteImage(ctx->native, b->image);
        b->image = storage;
        b->named = true;
    }
    *image = b->image;
    *width = b->width;
    *height = b->height;
    return RTG3D_OK;
}

void intelRTGMarkColor(struct RTGShaderContext* ctx, const struct RTG3DTarget* target)
{
    if (target) bufferByHandle(ctx, target->colors[0])->defined |= 1U;
}

LONG intelRTGQueueDraw(struct RTGShaderContext *ctx, const struct RTG3DDraw *draw, uint64_t *ticket)
{
    if (!draw || !ticket || !draw->bindings || draw->bindings->size < sizeof(*draw->bindings)) return RTG3D_INVALID;
    *ticket = 0;
    const struct RTG3DBindings *bind = draw->bindings;
    struct RTGProgram *p = programByHandle(ctx, draw->program);
    if (!p || bind->attribCount > 16 || (bind->attribCount && !bind->attribs)) return RTG3D_INVALID;
    if (bind->storageCount) return RTG3D_UNSUPPORTED;
    if ((bind->textureCount && !bind->textures) || (bind->uniformCount && !bind->uniforms)) return RTG3D_INVALID;

    struct IntelDrawBuffer buffers[17];
    ULONG n = 0;
    for (ULONG i = 0; i < bind->attribCount + !!draw->indexBuffer; ++i) {
        RTG3DHandle handle = i == bind->attribCount ? draw->indexBuffer : bind->attribs[i].buffer;
        struct RTGBuffer *b = bufferByHandle(ctx, handle);
        if (!b || b->width) return RTG3D_INVALID;
        buffers[n++] = (struct IntelDrawBuffer){handle, b->data, b->bytes};
    }
    LONG rc = packIntelDrawUniforms(&p->reflection, &p->layout, bind, p->uniforms);
    if (rc != RTG3D_OK) return rc;

    struct Intel3DImage* output;
    UWORD width, height;
    rc = intelRTGColorTarget(ctx, draw->target, &output, &width, &height);
    if (rc != RTG3D_OK) return rc;

    struct Intel3DSampler samplers[16];
    uint8_t mip_modes[16] = {0};
    if (p->layout.texture_count) {
        rc = lookupSamplers(ctx, p, bind, samplers, mip_modes);
        if (rc != RTG3D_OK) return rc;
        for (unsigned i = 0; i < p->layout.texture_count; ++i) {
            if (samplers[i].image == output) return RTG3D_INVALID;
        }
    }
    struct IntelDrawInput input = {buffers, n, {p->uniforms[0], p->uniforms[1]}, samplers, p->layout.texture_count, mip_modes};
    struct IntelDrawTarget target = {draw->target ? draw->target->colors[0] : 0, p->handle, width, height, ctx->api, ctx->native,
        p->native, &p->layout, ctx->exec, &ctx->geometry, output};
    rc = queueIntelCommand(&target, draw, &input, ticket);
    if (rc == RTG3D_OK && *ticket) intelRTGMarkColor(ctx, draw->target);
    return rc;
}

VOID intelRTGReleaseResources(struct RTGShaderContext *ctx)
{
    intelRTGReleaseCompiler(ctx);
    invalidateIntelGeometry(ctx->exec, ctx->api, ctx->native, &ctx->geometry, 0);
    while (ctx->buffers) intelRTGDeleteBuffer(ctx, ctx->buffers->handle);
    while (ctx->programs) intelRTGDeleteProgram(ctx, ctx->programs->handle);
}
