/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_batch.h"

bool intelRcsFillColor(enum IntelRenderFormat format, uint32_t pen, uint32_t* rgba);
const struct IntelLinkedColor* intelRcsColorProgram(void);

/* Full write-mask solid color. The low 16 or 32 bits of pen are its P96
 * memory-order bytes as a big-endian integer. The card serializes this
 * queue; a true return pins every mapping until pollIntelRcsQueue retires.
 * Rejected fills leave an already-pending submission and its vertices intact. */
bool submitIntelRcsFill(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs,
    const struct IntelOffscreenBatch* buffers, const struct IntelRcsRegion* vertex_upload,
    const struct IntelRenderSurface* target, unsigned x, unsigned y, unsigned width, unsigned height,
    uint32_t pen, const struct IntelUrbLimits* limits);
