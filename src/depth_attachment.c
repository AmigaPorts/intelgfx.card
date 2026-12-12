/* SPDX-License-Identifier: MPL-2.0 */
#include "depth_attachment.h"

uint32_t intelDepthAllocationSize(unsigned width, unsigned height)
{
    struct IntelDepthLayout layout;
    if (!sizeIntelDepthStencil(width, height, &layout)) {
        return 0;
    }

    return layout.depth_size + layout.stencil_size + 4095;
}

bool bindIntelDepthAttachment(const struct IntelP96Aperture* aperture, uintptr_t allocation, uint32_t request_size,
    unsigned width, unsigned height, struct IntelDepthAttachment* attachment)
{
    struct IntelDepthLayout layout;
    if (!aperture || !attachment || allocation < aperture->cpu || aperture->count > 2 ||
        !sizeIntelDepthStencil(width, height, &layout)) {
        return false;
    }

    uintptr_t offset = allocation - aperture->cpu;
    uint32_t bytes = layout.depth_size + layout.stencil_size;
    uint32_t skip = (uint32_t)(-allocation & 4095);
    if (offset >= aperture->bytes || request_size > aperture->bytes - offset ||
        skip > request_size || bytes > request_size - skip) {
        return false;
    }

    uint64_t address = aperture->address + offset + skip;
    for (unsigned i = 0; i < aperture->count; ++i) {
        const struct IntelRcsMapping* range = &aperture->pixels[i];
        if (range->writable && address >= range->address && bytes <= range->bytes &&
            address - range->address <= range->bytes - bytes) {
            *attachment = (struct IntelDepthAttachment){
                .depth = {address, layout.depth_size},
                .stencil = {address + layout.depth_size, layout.stencil_size}
            };
            return true;
        }
    }
    return false;
}
