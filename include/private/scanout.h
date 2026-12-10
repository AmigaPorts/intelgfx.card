/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "hardware.h"

struct IntelScanout {
    struct IntelPanelTiming panel;
    struct IntelPlane boot;
    ULONG pipe_size, plane_position, plane_offset;
    ULONG scaler_control[2], scaler_size[2];
    ULONG watermark[8], transition;
    ULONG saved_palette[256];
    UBYTE* memory;
    ULONG gpu_base, memory_size;
    ULONG aperture, stolen, data_size;
    BOOL active, indexed_supported, indexed_active;
};

BOOL acquireIntelScanout(struct IntelGraphics* card, struct IntelScanout* state);
void releaseIntelScanout(struct IntelGraphics* card, struct IntelScanout* state);
BOOL programIntelScanout(struct IntelGraphics* card, struct IntelScanout* state, ULONG offset,
    UWORD pitch, UWORD width, UWORD height, UWORD bytes, const UBYTE* palette);
void setIntelPalette(struct IntelGraphics* card, const struct IntelScanout* state,
    UWORD first, UWORD count, const UBYTE* palette);
void restoreIntelScanout(struct IntelGraphics* card, struct IntelScanout* state);
void blankIntelScanout(struct IntelGraphics* card, const struct IntelScanout* state, BOOL blank);
BOOL intelVerticalBlank(struct IntelGraphics* card, const struct IntelPanelTiming* panel);
