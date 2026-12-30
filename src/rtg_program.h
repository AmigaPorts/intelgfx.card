/* SPDX-License-Identifier: MPL-2.0 */
#pragma once
#include "intel_draw.h"
#include <rtg3d/driver.h>
#include <intelgfx/program.h>
#include <intelgfx/render.h>

struct ExecBase;
struct IntelShaderCache;
struct RTGShaderContext {
    struct ExecBase *exec;
    struct IntelShaderCache *shader_cache;
    struct IntelCompilerImage* compiler;
    struct Intel3DContext *native;
    const struct Intel3DInterface *api;
    UWORD width, height;
    ULONG serial, age;
#ifdef INTEL_GPU_DIAGNOSTICS
    ULONG textureBytes, textureLargest, textureEvictions, textureFails, mipUploads;
    ULONG draws[7], colorFails, textureArenaFallbacks;
#endif
    struct RTGProgram *programs;
    struct RTGBuffer *buffers;
    struct IntelGeometryCache geometry;
};
LONG intelRTGCreateProgram(struct RTGShaderContext *ctx, const struct RTG3DProgramInfo *info, RTG3DHandle *handle);
VOID intelRTGDeleteProgram(struct RTGShaderContext *ctx, RTG3DHandle handle);
LONG intelRTGReflect(struct RTGShaderContext *ctx, RTG3DHandle handle, ULONG interface, ULONG index, char *name, ULONG bytes, struct RTG3DReflection *result);
LONG intelRTGCreateBuffer(struct RTGShaderContext *ctx, const struct RTG3DResourceInfo *info, RTG3DHandle *handle);
VOID intelRTGDeleteBuffer(struct RTGShaderContext *ctx, RTG3DHandle handle);
LONG intelRTGTransferBuffer(struct RTGShaderContext *ctx, const struct RTG3DTransfer *info, BOOL upload);
LONG intelRTGColorTarget(struct RTGShaderContext* ctx, const struct RTG3DTarget* target,
    struct Intel3DImage** image, UWORD* width, UWORD* height);
void intelRTGMarkColor(struct RTGShaderContext* ctx, const struct RTG3DTarget* target);
LONG intelRTGQueueDraw(struct RTGShaderContext *ctx, const struct RTG3DDraw *draw, uint64_t *ticket);
VOID intelRTGReleaseResources(struct RTGShaderContext *ctx);
void intelRTGReleaseCompiler(struct RTGShaderContext* ctx);
LONG intelRTGValidate(struct RTGShaderContext* ctx, const struct RTG3DShaderSource* shader,
    ULONG version, char* log, ULONG logSize);
LONG intelRTGCompile(struct RTGShaderContext* ctx,
    const struct RTG3DProgramInfo* info, UBYTE** output, ULONG* size);
void clearIntelShaderCache(struct ExecBase* SysBase, struct IntelShaderCache* cache);
