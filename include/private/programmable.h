/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <intelgfx/render.h>
#include "render_owner.h"
#include "depth_state.h"

struct Intel3DResource;
struct IntelMipLayout;
struct Intel3DImage* uploadIntelMipImage(struct Intel3DContext* context, const struct IntelMipLayout* layout,
    const UBYTE* packed);

struct Intel3DImage* createIntelColorImage(struct Intel3DContext* context, unsigned width, unsigned height,
    const UBYTE* packed);
const struct RenderInfo* intelColorImageSurface(struct Intel3DContext* context, struct Intel3DImage* image);
uint64_t queueIntelColorRaster(struct Intel3DContext* context, struct Intel3DImage* image,
    const struct Intel3DDraw* draw, const struct IntelRasterOptions* raster);

struct Intel3DClearRect {
    UWORD x, y, width, height;
    ULONG rgba;
    const struct IntelRasterOptions* raster;
    struct Intel3DImage* image;
};

struct Intel3DDevice {
    struct IntelRenderOwner renderer;
    struct IntelGraphics* hardware;
    const struct IntelScanout* scanout;
    struct BoardInfo* board;
    struct Intel3DResource* vertices;
    struct Intel3DResource* images;
    unsigned contexts;
};

extern const struct Intel3DInterface intel3DInterface;

struct Intel3DContext* openIntel3D(struct Intel3DDevice* device, ULONG format, UWORD width, UWORD height);
struct Intel3DContext* openIntel3DOnBoard(struct Library* library, const struct RenderInfo* surface,
    UWORD width, UWORD height);
uint64_t queueIntel3DClears(struct Intel3DContext* context, const struct Intel3DClearRect* clears, unsigned count);

struct Intel3DVertices* uploadIntelIndexedVertices(struct Intel3DContext* context, const FLOAT* vertices,
    ULONG count, UWORD slots, const uint32_t* indices, ULONG index_count);
ULONG intelGeometryCacheBudget(struct Intel3DContext *context);

bool prepareIntelDepthTarget(struct Intel3DContext* context);
uint64_t queueIntelRaster(struct Intel3DContext* context, const struct Intel3DDraw* draw,
    const struct IntelRasterOptions* raster);
