/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "blitter_copy.h"
#include "render_fixture.h"

/* In order: private BCS queue, four PPGTT table pages, command page, source,
 * destination and overlap scratch. The three closed data pages include their
 * own row padding and guards. Only the test monitor's card allocator supplies
 * this workspace. The caller retains all state through engine close. */
#define INTEL_BLT_PROBE_BYTES (INTEL_BCS_QUEUE_BYTES + 8U * 4096U)

void verifyIntelBcsFixture(struct IntelRcsQueue* queue, struct IntelRcsEngine* engine,
    const struct IntelRcsRegisters* regs, struct IntelRcsMapping mappings[4],
    const struct IntelRcsRegion* all, unsigned polls, struct IntelFixtureReport* report);
