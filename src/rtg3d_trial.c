/* SPDX-License-Identifier: MPL-2.0 */
#include "rtg3d_trial.h"
#include "rtg_program.h"
#include "programmable.h"

#include <boardinfo.h>
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <dos/dosextens.h>
#include <proto/dos.h>
#include <proto/Picasso96.h>
#include <proto/rtg3d.h>

struct TrialContext {
    struct IntelRTGTrialProvider* trial;
    struct Intel3DContext* native;
    ULONG width, height;
    RTG3DFence fence, completed;
    uint64_t ticket;
    struct RTGShaderContext shader;
};

static LONG openTrial(APTR board, const struct RTG3DOpenInfo* info, APTR* context)
{
    struct IntelRTGTrialProvider* trial = board;
    struct ExecBase* SysBase = trial->board->ExecBase;
    struct Library* P96Base = OpenLibrary("Picasso96API.library", 2);
    if (!P96Base) {
        return RTG3D_NO_PROVIDER;
    }

    struct TrialContext* state = AllocMem(sizeof(*state), MEMF_PUBLIC | MEMF_CLEAR);
    if (!state) {
        CloseLibrary(P96Base);
        return RTG3D_NO_MEMORY;
    }

    struct RenderInfo surface;
    LONG lock = p96LockBitMap(info->bitmap, (UBYTE*)&surface, sizeof(surface));
    if (lock) {
        state->width = p96GetBitMapAttr(info->bitmap, P96BMA_WIDTH);
        state->height = p96GetBitMapAttr(info->bitmap, P96BMA_HEIGHT);
        if (info->size >= sizeof(*info) && (info->drawableWidth || info->drawableHeight)) {
            ULONG width = info->drawableWidth;
            ULONG height = info->drawableHeight;
            if (width > state->width || height > state->height) {
                width = height = 0;
            }
            state->width = width;
            state->height = height;
        }

        if (state->width && state->height && state->width <= 4096 && state->height <= 4096) {
            state->native = openIntel3DOnBoard(trial->card, &surface, state->width, state->height);
        }
        p96UnlockBitMap(info->bitmap, lock);
    }
    CloseLibrary(P96Base);

    if (!state->native) {
        FreeMem(state, sizeof(*state));
        return RTG3D_UNSUPPORTED;
    }

    state->shader = (struct RTGShaderContext){.exec = SysBase, .shader_cache = &trial->shaders,
        .native = state->native, .api = &intel3DInterface, .width = state->width, .height = state->height};
    state->trial = trial;
    *context = state;
    return RTG3D_OK;
}

static VOID closeTrial(APTR context)
{
    struct TrialContext* state = context;
    struct ExecBase* SysBase = state->trial->board->ExecBase;
#ifdef INTEL_GPU_DIAGNOSTICS
    struct DosLibrary* DOSBase = (void*)OpenLibrary("dos.library", 37);
    if (DOSBase) {
        BPTR file = Open("T:IntelDrawReport", MODE_NEWFILE);
        if (file) {
            struct RTGShaderContext* shader = &state->shader;
            VFPrintf(file, "Draw statuses OK unsupported invalid busy noMemory lost noProvider: %ld %ld %ld %ld %ld %ld %ld\n",
                shader->draws);
            ULONG args[] = {shader->textureBytes,shader->textureLargest,shader->textureEvictions,
                shader->textureFails, shader->mipUploads, shader->textureArenaFallbacks};
            VFPrintf(file, "Texels uploaded bytes %lu largest %lu evicted %lu failed %lu mipChains %lu arenaFallbacks %lu\n", args);
            VFPrintf(file, "Draw allocation failures range %lu depth %lu hostVertices %lu hostIndices %lu vertexRegion %lu\n",
                shader->geometry.failures);
            ULONG geometry[] = {shader->geometry.hits, shader->geometry.uploads, shader->geometry.largest,
                shader->geometry.failedBytes, shader->colorFails};
            VFPrintf(file, "Geometry hits %lu uploads %lu largest %lu failedBytes %lu colorAllocFailures %lu\n", geometry);
            uint64_t address = intelVertexDmaAddress(shader->native);
            ULONG address_words[] = {(ULONG)(address >> 32), (ULONG)address};
            VFPrintf(file, "Vertex DMA bus address %08lx:%08lx\n", address_words);
            Close(file);
        }
        CloseLibrary((struct Library*)DOSBase);
    }
#endif
    intelRTGReleaseResources(&state->shader);
    if (intel3DInterface.close(state->native)) {
        FreeMem(state, sizeof(*state));
    }
}

static LONG capsTrial(APTR context, struct RTG3DCaps* caps)
{
    if (!context || !caps || caps->size < sizeof(*caps)) {
        return RTG3D_INVALID;
    }

    static const struct RTG3DCaps limits = {
        .size = sizeof(*caps),
        .maxImageWidth = 4096,
        .maxImageHeight = 4096,
        .features = RTG3D_CAP_DEPTH_STENCIL | RTG3D_CAP_DEPTH_BIAS | RTG3D_CAP_SHADER_VALIDATION |
            RTG3D_CAP_DRAWABLE_READBACK | RTG3D_CAP_IMAGE_TARGET,
        .maxTextureUnits = 16,
        .maxVertexAttributes = 16,
        .maxColorAttachments = 1
    };
    *caps = limits;
    return RTG3D_OK;
}

static LONG pollTrial(APTR context, RTG3DFence fence)
{
    struct TrialContext* state = context;
    if (!fence || fence > state->fence) {
        return RTG3D_INVALID;
    }

    if (fence <= state->completed) {
        return RTG3D_OK;
    }

    enum Intel3DStatus status = intel3DInterface.status(state->native, state->ticket);
    if (status == INTEL_3D_RETIRED) {
        state->completed = fence;
        return RTG3D_OK;
    }
    if (status == INTEL_3D_QUEUED || status == INTEL_3D_SUBMITTED) {
        return RTG3D_BUSY;
    }

    return RTG3D_DEVICE_LOST;
}

static LONG waitTrial(APTR context, RTG3DFence fence)
{
    struct TrialContext* state = context;
    LONG status = pollTrial(context, fence);
    if (status == RTG3D_BUSY) {
        if (!intel3DInterface.finish(state->native)) {
            return RTG3D_DEVICE_LOST;
        }

        status = pollTrial(context, fence);
    }

    return status;
}

static UBYTE colorByte(float value)
{
    if (!(value > 0.0f)) {
        return 0;
    }
    if (value >= 1.0f) {
        return 255;
    }

    return (UBYTE)(int)(value * 255.0f + 0.5f);
}

static LONG submitTrial(APTR context, const struct RTG3DCommand* commands, ULONG count, RTG3DFence* fence)
{
    struct TrialContext* state = context;
    struct Intel3DClearRect clears[4];
    struct IntelRasterOptions rasters[4];
    if (!commands || !fence || !count || count > sizeof(clears) / sizeof(*clears) || state->fence == ~0UL) {
        return RTG3D_INVALID;
    }
    if (count == 1 && commands->size >= sizeof(*commands) && commands->kind == RTG3D_DRAW) {
        uint64_t ticket;
        LONG rc = intelRTGQueueDraw(&state->shader, &commands->data.draw, &ticket);
#ifdef INTEL_GPU_DIAGNOSTICS
        if (rc <= RTG3D_OK && rc >= RTG3D_NO_PROVIDER) {
            ++state->shader.draws[-rc];
        }
#endif
        if (rc != RTG3D_OK) return rc;
        if (ticket) state->ticket = ticket;
        *fence = ++state->fence;
        if (!state->ticket) state->completed = *fence;
        return RTG3D_OK;
    }

    for (unsigned i = 0; i < count; ++i) {
        const struct RTG3DCommand* command = &commands[i];
        if (command->size < sizeof(*command) || command->kind != RTG3D_CLEAR) {
            return RTG3D_UNSUPPORTED;
        }

        const struct RTG3DClear* clear = &command->data.clear;
        const struct RTG3DRect* rect = &clear->rect;
        struct Intel3DImage* output;
        UWORD width, height;
        LONG status = intelRTGColorTarget(&state->shader, clear->target, &output, &width, &height);
        if (status != RTG3D_OK) return status;
        if (output && (clear->mask & (0x0100UL | 0x0400UL))) return RTG3D_UNSUPPORTED;
        if (!clear->mask || (clear->mask & ~(0x4000UL | 0x0100UL | 0x0400UL)) || clear->colorWriteMask > 15 ||
            rect->x < 0 || rect->y < 0 || (ULONG)rect->x >= width || (ULONG)rect->y >= height ||
            rect->width > width - (ULONG)rect->x || rect->height > height - (ULONG)rect->y ||
            !rect->width || !rect->height) {
            return RTG3D_INVALID;
        }

        ULONG rgba = (ULONG)colorByte(clear->color[0]) << 24 | (ULONG)colorByte(clear->color[1]) << 16 |
            (ULONG)colorByte(clear->color[2]) << 8 | colorByte(clear->color[3]);
        bool depth = (clear->mask & 0x0100) != 0;
        bool stencil = (clear->mask & 0x0400) != 0;
        if ((depth || stencil) && !prepareIntelDepthTarget(state->native)) {
            return RTG3D_NO_MEMORY;
        }
        const struct IntelStencilFace replace = {
            .compare = 0x0207, .fail = 0x1e01, .depth_fail = 0x1e01, .pass = 0x1e01,
            .reference = (UBYTE)clear->stencil, .compare_mask = 255, .write_mask = (UBYTE)clear->stencilWriteMask
        };
        rasters[i] = (struct IntelRasterOptions){
            .color_mask = (clear->mask & 0x4000) ? clear->colorWriteMask : 0,
            .depth_near = clear->depth, .depth_far = clear->depth,
            .tests = {.depth_test = depth, .depth_write = depth, .stencil_test = stencil,
                .compare = 0x0207, .front = replace, .back = replace}
        };
        clears[i] = (struct Intel3DClearRect){
            rect->x, output ? (ULONG)rect->y : height - rect->y - rect->height, rect->width, rect->height, rgba,
            depth || stencil || rasters[i].color_mask != 15 ? &rasters[i] : NULL, output
        };
    }

    uint64_t ticket = queueIntel3DClears(state->native, clears, count);
    if (!ticket) {
        return RTG3D_BUSY;
    }

    for (unsigned i = 0; i < count; ++i) {
        intelRTGMarkColor(&state->shader, commands[i].data.clear.target);
    }
    state->ticket = ticket;
    *fence = ++state->fence;
    return RTG3D_OK;
}

static LONG presentTrial(APTR context, const struct RTG3DPresentInfo* info, RTG3DFence* fence)
{
    struct TrialContext* state = context;
    if (!info || info->size < sizeof(*info) || !info->bitmap || !fence || state->fence == ~0UL) {
        return RTG3D_INVALID;
    }

    const struct RTG3DRect* rect = &info->sourceRect;
    if (info->source || info->destX < 0 || info->destY < 0 || info->destX > 4096 || info->destY > 4096 ||
        rect->x < 0 || rect->y < 0 || (ULONG)rect->x >= state->width || (ULONG)rect->y >= state->height ||
        rect->width > state->width - (ULONG)rect->x || rect->height > state->height - (ULONG)rect->y ||
        !rect->width || !rect->height || info->after > state->fence) {
        return RTG3D_INVALID;
    }

    struct ExecBase* SysBase = state->trial->board->ExecBase;
    struct Library* P96Base = OpenLibrary("Picasso96API.library", 2);
    if (!P96Base) {
        return RTG3D_NO_PROVIDER;
    }

    struct RenderInfo dest;
    LONG lock = p96LockBitMap(info->bitmap, (UBYTE*)&dest, sizeof(dest));
    LONG status = RTG3D_INVALID;
    if (lock) {
        ULONG width = p96GetBitMapAttr(info->bitmap, P96BMA_WIDTH);
        ULONG height = p96GetBitMapAttr(info->bitmap, P96BMA_HEIGHT);
        if ((APTR)p96GetBitMapAttr(info->bitmap, P96BMA_BOARDMEMBASE) == state->trial->board->MemoryBase &&
            (ULONG)info->destX < width && (ULONG)info->destY < height &&
            rect->width <= width - info->destX && rect->height <= height - info->destY) {
            if (intel3DInterface.present(state->native, &dest, rect->x, rect->y, info->destX, info->destY,
                    rect->width, rect->height)) {
                state->completed = ++state->fence;
                *fence = state->completed;
                status = RTG3D_OK;
            } else {
                status = RTG3D_DEVICE_LOST;
            }
        }
        p96UnlockBitMap(info->bitmap, lock);
    }
    CloseLibrary(P96Base);
    return status;
}

static LONG createTrial(APTR c, const struct RTG3DResourceInfo* info, RTG3DHandle* handle)
{
    return intelRTGCreateBuffer(&((struct TrialContext*)c)->shader, info, handle);
}
static VOID destroyTrial(APTR c, RTG3DHandle handle)
{
    intelRTGDeleteBuffer(&((struct TrialContext*)c)->shader, handle);
}
static LONG uploadTrial(APTR c, const struct RTG3DTransfer* xfer)
{
    return intelRTGTransferBuffer(&((struct TrialContext*)c)->shader, xfer, TRUE);
}
static LONG readTrial(APTR c, const struct RTG3DTransfer* xfer)
{
    struct TrialContext* state = c;
    if (!state || !xfer || xfer->size < sizeof(*xfer)) {
        return RTG3D_INVALID;
    }
    if (xfer->resource != RTG3D_DEFAULT_DRAWABLE) {
        return intelRTGTransferBuffer(&state->shader, xfer, FALSE);
    }
    if (xfer->offset || xfer->level || !xfer->data || !xfer->width || !xfer->height ||
        xfer->x >= state->width || xfer->y >= state->height ||
        xfer->width > state->width - xfer->x || xfer->height > state->height - xfer->y) {
        return RTG3D_INVALID;
    }

    /* Context dimensions are at most 4096. Check the last requested RGBA
     * byte without overflowing an Amiga ULONG, including for large strides. */
    ULONG row = xfer->width * 4;
    if (xfer->rowBytes < row || xfer->byteCount < row ||
        xfer->height - 1 > (xfer->byteCount - row) / xfer->rowBytes) {
        return RTG3D_INVALID;
    }

    ULONG lastByte = (xfer->height - 1) * xfer->rowBytes + row - 1;
    if ((uintptr_t)xfer->data > UINTPTR_MAX - lastByte) {
        return RTG3D_INVALID;
    }

    struct RenderInfo surface;
    const struct Intel3DInterface* api = state->shader.api;
    if (!api->finish(state->native) || !api->target(state->native, &surface)) {
        return RTG3D_DEVICE_LOST;
    }
    ULONG cpp;
    switch (surface.RGBFormat) {
        case RGBFB_R5G6B5PC: cpp = 2; break;
        case RGBFB_R8G8B8A8:
        case RGBFB_B8G8R8A8: cpp = 4; break;
        default: return RTG3D_UNSUPPORTED;
    }
    if (!surface.Memory || surface.BytesPerRow <= 0 ||
        (ULONG)surface.BytesPerRow < state->width * cpp) {
        return RTG3D_DEVICE_LOST;
    }

    for (ULONG y = 0; y < xfer->height; ++y) {
        ULONG top = state->height - 1 - (xfer->y + y);
        const volatile UBYTE* in = (const volatile UBYTE*)surface.Memory +
            top * (ULONG)surface.BytesPerRow + xfer->x * cpp;
        UBYTE* out = (UBYTE*)xfer->data + y * xfer->rowBytes;
        for (ULONG x = 0; x < xfer->width; ++x) {
            if (cpp == 2) {
                unsigned pixel = in[0] | ((unsigned)in[1] << 8);
                out[0] = ((pixel >> 11) * 255 + 15) / 31;
                out[1] = (((pixel >> 5) & 63) * 255 + 31) / 63;
                out[2] = ((pixel & 31) * 255 + 15) / 31;
                out[3] = 255;
            } else {
                BOOL bgra = surface.RGBFormat == RGBFB_B8G8R8A8;
                out[0] = in[bgra ? 2 : 0];
                out[1] = in[1];
                out[2] = in[bgra ? 0 : 2];
                out[3] = in[3];
            }
            in += cpp;
            out += 4;
        }
    }
    state->completed = state->fence;
    return RTG3D_OK;
}
static LONG compileTrial(APTR c, const struct RTG3DProgramInfo* p, RTG3DHandle* handle)
{
    return intelRTGCreateProgram(&((struct TrialContext*)c)->shader, p, handle);
}
static VOID deleteProgramTrial(APTR c, RTG3DHandle handle)
{
    intelRTGDeleteProgram(&((struct TrialContext*)c)->shader, handle);
}
static LONG reflectTrial(APTR c, RTG3DHandle p, ULONG interface, ULONG index,
    char* name, ULONG length, struct RTG3DReflection* result)
{
    return intelRTGReflect(&((struct TrialContext*)c)->shader, p, interface, index, name, length, result);
}

static LONG validateTrial(APTR context, const struct RTG3DShaderSource* shader, ULONG version,
    char* log, ULONG logSize)
{
    struct TrialContext* state = context;
    return state ? intelRTGValidate(state->shader.exec, shader, version, log, logSize) : RTG3D_INVALID;
}

static const struct RTG3DShaderOperations ops = {
    .base = {sizeof(ops), RTG3D_ABI_VERSION, openTrial, closeTrial, capsTrial,
    createTrial, destroyTrial, uploadTrial, readTrial, compileTrial, deleteProgramTrial, reflectTrial,
    submitTrial, pollTrial, waitTrial, presentTrial},
    .validateShader = validateTrial
};

LONG intelRTGTrialRegistration(struct IntelRTGTrialProvider* trial, struct Library* card,
    struct BoardInfo* board, struct Library* RTG3DBase, ULONG add)
{
    struct ExecBase* SysBase = board->ExecBase;
    if (add) {
        if (!trial->shader_cache_initialized) {
            InitSemaphore(&trial->shaders.lock);
            trial->shader_cache_initialized = TRUE;
        }
        trial->card = card;
        trial->board = board;
        trial->provider = (struct RTG3DProvider){sizeof(trial->provider), RTG3D_ABI_VERSION,
            (CONST_STRPTR)card->lib_Node.ln_Name, board->MemoryBase, trial, &ops.base, board->BoardNum};

        return RTG3DRegisterProvider(&trial->provider);
    }

    LONG result = RTG3DUnregisterProvider(&trial->provider);
    if (result == RTG3D_OK) {
        clearIntelShaderCache(SysBase, &trial->shaders);
    }
    return result;
}
