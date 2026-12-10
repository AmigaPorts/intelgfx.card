/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_queue.h"

#define INTEL_KBL_STATE_BYTES 3840U

/* Encode the initial, nonrasterizing Gen9 render state in a private page.
 * The command length ends before the state data stored in the same page. */
uint32_t buildIntelKblInitialState(volatile uint32_t* page, uint32_t capacity, uint64_t address);

/* Call after qualifyIntelKblCache on a freshly opened render engine.
 * The serialized engine owner retains this dedicated read-only PPGTT mapping
 * until queue release. A timeout preserves the allocation and the submission;
 * a retry polls the same request. The next saved context may be restored only
 * after the normal ring fence, saved head and context completion all agree. */
bool prepareIntelKblColorContext(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, uint16_t device_id,
    unsigned mapping, const struct IntelRcsRegion* storage, unsigned polls);
