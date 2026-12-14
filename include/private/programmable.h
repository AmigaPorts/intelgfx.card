/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <intelgfx/render.h>
#include "render_owner.h"
#include "depth_state.h"

struct Intel3DResource;
struct IntelMipLayout;
bool intelImageInTexelArena(const struct Intel3DImage* image);
bool intelMipImageUsesArena(const struct Intel3DContext* context, const struct IntelMipLayout* layout);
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
    struct Intel3DResource* programs;
    unsigned contexts;
    APTR vertex_dma_allocation;
    struct IntelRcsRegion vertex_dma;
};

extern const struct Intel3DInterface intel3DInterface;

struct Intel3DContext* openIntel3D(struct Intel3DDevice* device, ULONG format, UWORD width, UWORD height);
struct Intel3DContext* openIntel3DOnBoard(struct Library* library, const struct RenderInfo* surface,
    UWORD width, UWORD height);
uint64_t queueIntel3DClears(struct Intel3DContext* context, const struct Intel3DClearRect* clears, unsigned count);

struct IntelVertexUpload {
    struct Intel3DVertices* vertices;
    volatile uint32_t* words;
    unsigned index_width;
};

bool allocIntelVertexUpload(struct Intel3DContext* context, ULONG count, UWORD slots, ULONG index_count,
    ULONG maximum_index, struct IntelVertexUpload* upload);
bool publishIntelVertexUpload(struct Intel3DContext* context, const struct IntelVertexUpload* upload);
#ifdef INTEL_GPU_DIAGNOSTICS
uint64_t intelVertexDmaAddress(const struct Intel3DContext* context);
#endif

ULONG intelGeometryCacheBudget(struct Intel3DContext *context);

bool prepareIntelDepthTarget(struct Intel3DContext* context);
uint64_t queueIntelRaster(struct Intel3DContext* context, const struct Intel3DDraw* draw,
    const struct IntelRasterOptions* raster);
