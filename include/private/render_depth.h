/* SPDX-License-Identifier: MPL-2.0 */
#ifndef INTEL_RENDER_DEPTH_H
#define INTEL_RENDER_DEPTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct IntelDepthLayout {
    uint32_t depth_size;
    uint32_t stencil_size;
    uint32_t depth_pitch;
    uint32_t stencil_pitch;
};

struct IntelDepthStorage {
    uint64_t address;
    uint32_t size;
};

bool sizeIntelDepthStencil(unsigned width, unsigned height, struct IntelDepthLayout* layout);
bool encodeIntelDepthStencil(unsigned width, unsigned height, unsigned mocs_index,
    struct IntelDepthStorage depth, struct IntelDepthStorage stencil, uint32_t* words, size_t count);

#endif
