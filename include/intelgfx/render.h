/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <exec/types.h>
#include <stdint.h>

struct BoardInfo;
struct Library;
struct RenderInfo;
struct Intel3DContext;
struct Intel3DProgram;
struct Intel3DVertices;
struct Intel3DImage;

#define INTEL_3D_INTERFACE_VERSION 1

enum Intel3DStatus {
    INTEL_3D_UNKNOWN,
    INTEL_3D_QUEUED,
    INTEL_3D_SUBMITTED,
    INTEL_3D_RETIRED,
    INTEL_3D_CANCELED,
    INTEL_3D_INDETERMINATE
};

enum Intel3DWrap {
    INTEL_3D_REPEAT,
    INTEL_3D_MIRROR,
    INTEL_3D_CLAMP
};

struct Intel3DSampler {
    struct Intel3DImage* image;
    UBYTE wrap_s, wrap_t;
    BOOL linear_min, linear_mag;
};

struct Intel3DDraw {
    struct Intel3DProgram* program;
    struct Intel3DVertices* vertices;
    const struct Intel3DSampler* samplers;
    const uint32_t* uniforms[2]; /* VS/PS native-endian words, copied at queue time. */
    ULONG uniform_words[2];
    ULONG first, count;
    UWORD sampler_count;
    UWORD x0, y0, x1, y1;
    BOOL flip_y;
};

/* A context owns a linear, card-resident render target. Open uses a locked
 * P96 surface to identify its board and select the target pixel format.
 * The caller may release the identifying lock as soon as open returns.
 *
 * The card must stay open. Serialize calls belonging to the same context.
 * Uploads and queued draw inputs are immutable through their last fence.
 * A draw queues a triangle list. Zero is rejection or queue backpressure.
 * Call flush to submit a partial batch. Synchronize before consuming the
 * render target in another engine or by the CPU. */
struct Intel3DInterface {
    ULONG version, size;
    struct Intel3DContext* (*open)(struct Library* card, const struct RenderInfo* board_surface,
        UWORD width, UWORD height);
    BOOL (*close)(struct Intel3DContext* context);
    struct Intel3DProgram* (*createProgram)(struct Intel3DContext* context, const void* binary, ULONG bytes);
    void (*deleteProgram)(struct Intel3DContext* context, struct Intel3DProgram* program);
    struct Intel3DVertices* (*uploadVertices)(struct Intel3DContext* context,
        const FLOAT* attributes, ULONG count, UWORD slots);
    void (*deleteVertices)(struct Intel3DContext* context, struct Intel3DVertices* vertices);
    struct Intel3DImage* (*uploadImage)(struct Intel3DContext* context,
        const UBYTE* rgba, UWORD width, UWORD height, ULONG pitch);
    void (*deleteImage)(struct Intel3DContext* context, struct Intel3DImage* image);
    uint64_t (*queue)(struct Intel3DContext* context, const struct Intel3DDraw* draw);
    BOOL (*flush)(struct Intel3DContext* context);
    enum Intel3DStatus (*status)(struct Intel3DContext* context, uint64_t ticket);
    BOOL (*finish)(struct Intel3DContext* context);
    BOOL (*target)(struct Intel3DContext* context, struct RenderInfo* surface);

    /* Check size before use. The caller clips the destination rectangle and
     * retains its P96 surface lock through the call. The Intel copy engine
     * reads the render target after its pending draws retire. */
    BOOL (*present)(struct Intel3DContext* context, const struct RenderInfo* destination,
        WORD sx, WORD sy, WORD dx, WORD dy, WORD width, WORD height);

    /* Check size before use. Queue a full color-mask clear in the same
     * stream as draws. The packed color is 0xRRGGBBAA. */
    uint64_t (*clearColor)(struct Intel3DContext* context, UWORD x, UWORD y,
        UWORD width, UWORD height, ULONG rgba);
};
