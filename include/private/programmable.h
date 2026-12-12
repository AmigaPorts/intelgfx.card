/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <intelgfx/render.h>
#include "render_owner.h"

struct Intel3DResource;

struct Intel3DClearRect {
    UWORD x, y, width, height;
    ULONG rgba;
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
