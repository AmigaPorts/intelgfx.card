/* SPDX-License-Identifier: MPL-2.0 */
#ifndef INTEL_DEPTH_ATTACHMENT_H
#define INTEL_DEPTH_ATTACHMENT_H

#include "render_depth.h"
#include "render_drawable.h"

struct IntelDepthAttachment {
    struct IntelDepthStorage depth;
    struct IntelDepthStorage stencil;
};

/* The caller owns a P96 allocation of request_size bytes until the last GPU use. */
uint32_t intelDepthAllocationSize(unsigned width, unsigned height);
bool bindIntelDepthAttachment(const struct IntelP96Aperture* aperture, uintptr_t allocation, uint32_t request_size,
    unsigned width, unsigned height, struct IntelDepthAttachment* attachment);

#endif
