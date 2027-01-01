/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "blitter_copy.h"
#include "scanout.h"

struct BoardInfo;
struct RenderInfo;

struct IntelBlitter {
    struct IntelRcsEngine engine;
    struct IntelRcsQueue queue;
    struct IntelRcsRegisters regs;
    struct IntelRcsMapping mappings[3];
    struct IntelRcsRegion batch;
    struct IntelGraphics* hardware;
#ifdef __amigaos4__
    struct Interrupt reset;
#else
    UWORD reset_stub[13];
#endif
};

enum IntelBltSource {
    INTEL_BLT_BITMAP,
    INTEL_BLT_RENDER_TARGET
};

enum IntelBltCopyResult {
    INTEL_BLT_COPY_REJECTED,
    INTEL_BLT_COPY_RETIRED,
    INTEL_BLT_COPY_ABORTED
};

enum IntelBltCopyResult copyIntelBltRect(struct BoardInfo* board, const struct RenderInfo* src,
    const struct RenderInfo* dst, WORD sx, WORD sy, WORD dx, WORD dy, WORD width, WORD height, ULONG format,
    enum IntelBltSource source);

void installIntelBlitter(struct IntelBlitter* blitter, struct IntelGraphics* hardware,
    const struct IntelScanout* scanout, struct BoardInfo* board);
