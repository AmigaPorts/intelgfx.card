/* SPDX-License-Identifier: MIT */
#pragma once

#include <intelgfx/program.h>
#include <intelgfx/render.h>
#include <rtg3d/driver.h>

/* Binding-owned handles have already passed the provider's table lookup.
 * All CPU ranges are live until queueIntelCommand returns. */
struct IntelDrawBuffer {
    RTG3DHandle handle;
    const unsigned char *data;
    ULONG bytes;
};

struct ExecBase;

#ifdef INTEL_GPU_DIAGNOSTICS
enum IntelDrawAllocation {
    INTEL_DRAW_ALLOCATION_RANGE, INTEL_DRAW_ALLOCATION_DEPTH,
    INTEL_DRAW_ALLOCATION_HOST_VERTICES, INTEL_DRAW_ALLOCATION_HOST_INDICES,
    INTEL_DRAW_ALLOCATION_VERTEX_REGION, INTEL_DRAW_ALLOCATION_COUNT
};
#endif

struct IntelGeometryCache {
    struct IntelGeometryEntry *first;
    unsigned count;
    ULONG bytes;
#ifdef INTEL_GPU_DIAGNOSTICS
    ULONG failures[INTEL_DRAW_ALLOCATION_COUNT];
    ULONG hits, uploads, largest, failedBytes;
#endif
};

void invalidateIntelGeometry(struct ExecBase *exec, const struct Intel3DInterface *api, struct Intel3DContext *ctx,
    struct IntelGeometryCache *cache, RTG3DHandle buffer);

struct IntelDrawTarget {
    RTG3DHandle color, program;
    UWORD width, height;
    const struct Intel3DInterface *api;
    struct Intel3DContext *context;
    struct Intel3DProgram *executable;
    const struct IntelLinkedColor *layout;
    struct ExecBase *exec;
    struct IntelGeometryCache *cache;
    struct Intel3DImage *image;
};

struct IntelDrawInput {
    const struct IntelDrawBuffer *buffers;
    ULONG count;
    const ULONG *uniforms[2];
    const struct Intel3DSampler *samplers;
    unsigned sampler_count;
    const uint8_t* mip_modes;
};

/* The caller resolves the frontend's uniform locations and texture units from
 * program reflection before calling. The native ticket stays binding-local. */
LONG queueIntelCommand(const struct IntelDrawTarget *target, const struct RTG3DDraw *draw,
    const struct IntelDrawInput *input, uint64_t *ticket);

/* Resolve canonical per-uniform logical values into the stage placements
 * supplied by the linked Intel program. Buffers belong to the caller. */
LONG packIntelDrawUniforms(const struct IntelProgramReflection *reflection, const struct IntelLinkedColor *layout,
    const struct RTG3DBindings *bindings, ULONG *stage[2]);
