/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_queue.h"

struct BoardInfo;

/* The command and its target occupy two adjacent virtual pages, requiring
 * four private page-table pages. All memory comes from one owned allocation. */
#define INTEL_RCS_PROBE_BYTES (INTEL_RCS_QUEUE_BYTES + 6U * 4096U)

enum IntelRcsProbeResult {
    INTEL_RCS_PROBE_FAILED,
    INTEL_RCS_PROBE_PASSED,
    INTEL_RCS_PROBE_PINNED
};

struct IntelRcsProbe {
    struct IntelRcsQueue queue;
    struct IntelRcsEngine engine;
    struct IntelRcsMapping mappings[2];
    struct IntelRcsRegisters regs;
    void* allocation;
};

enum IntelRcsProbeResult verifyIntelRcsCopy(struct IntelRcsProbe* probe,
    const struct IntelRcsRegion* workspace, unsigned polls);

/* Card-internal diagnostic. Called with the board's normal PCI claim and
 * serialization. If pinned, retain the probe and board until release succeeds. */
enum IntelRcsProbeResult verifyIntelRcsBoard(struct IntelRcsProbe* probe,
    struct IntelGraphics* card, const struct IntelScanout* scanout, struct BoardInfo* board, unsigned polls);
bool releaseIntelRcsProbe(struct IntelRcsProbe* probe, struct BoardInfo* board, unsigned polls);
