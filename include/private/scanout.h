/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "hardware.h"

struct IntelScanout {
    struct IntelPanelTiming panel;
    struct IntelPlane boot;
    ULONG pipe_size, plane_position, plane_offset;
    ULONG scaler_control[2], scaler_size[2];
    ULONG watermark[8], transition;
    UBYTE* memory;
    ULONG gpu_base, memory_size;
    BOOL active;
};

BOOL acquireIntelScanout(struct IntelGraphics* card, struct IntelScanout* state);
void releaseIntelScanout(struct IntelGraphics* card, struct IntelScanout* state);
BOOL programIntelScanout(struct IntelGraphics* card, struct IntelScanout* state, ULONG offset,
    UWORD pitch, UWORD width, UWORD height, UWORD bytes);
void restoreIntelScanout(struct IntelGraphics* card, struct IntelScanout* state);
void blankIntelScanout(struct IntelGraphics* card, const struct IntelScanout* state, BOOL blank);
BOOL intelVerticalBlank(struct IntelGraphics* card, const struct IntelPanelTiming* panel);
