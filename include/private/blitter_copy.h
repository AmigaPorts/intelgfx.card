/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_queue.h"
#include <stddef.h>

struct IntelBltSurface {
    unsigned mapping;
    // Byte offset to pixel (0, 0) in the mapping.
    uint32_t offset, pitch, width, height;
};

struct IntelBltRect {
    unsigned x, y, width, height;
};

/* Linear, uncompressed surfaces in the owner's uncached VRAM mappings.
 * Source and destination use the same bytes per pixel. Overlapping views
 * outside a shared pixel grid need disjoint scratch. No command is written unless
 * the complete transfer fits. These packets are exclusive to BlitterCS. */
size_t encodeIntelBcsCopy(const struct IntelRcsMapping* mappings, unsigned count,
    const struct IntelBltSurface* src, const struct IntelBltSurface* dst,
    struct IntelBltRect rect, unsigned dst_x, unsigned dst_y, unsigned bytes_per_pixel,
    unsigned scratch_mapping, uint32_t* words, size_t capacity);

/* XY_COLOR_BLT on a linear destination. A fill takes the native little-endian
 * pixel value. Inversion ignores color and preserves alpha at 32 bpp. */
enum IntelBltColorOp { INTEL_BLT_FILL, INTEL_BLT_INVERT };
size_t encodeIntelBcsColor(const struct IntelRcsMapping* mappings, unsigned count,
    const struct IntelBltSurface* dst, struct IntelBltRect rect, unsigned bytes_per_pixel,
    enum IntelBltColorOp op, uint32_t color, uint32_t* words, size_t capacity);

/* Append to a trusted BCS ring after MI_BATCH_BUFFER_START returns. The
 * owner's GGTT-mapped completion slot stays pinned through context retirement.
 * The CPU must check both words plus the BCS status before releasing memory. */
size_t encodeIntelBcsFence(const struct IntelRcsRegion* completion, uint32_t offset, uint32_t sequence,
    uint32_t* words, size_t capacity);

/* Blitter logical context: PPHWSP, two save pages, then private ring,
 * completion and global HWS pages. The PCI owner serializes all access,
 * including RCS-to-BCS ownership changes for shared pixel storage. */
#define INTEL_BCS_CONTEXT_PAGES 3U
#define INTEL_BCS_QUEUE_BYTES ((INTEL_BCS_CONTEXT_PAGES + 3U) * 4096U)
bool initIntelBcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegion* storage,
    const struct IntelRcsRegion* tables, const struct IntelRcsMapping* mappings, unsigned count, uint32_t context_id);
bool openIntelBcsEngine(struct IntelRcsEngine* engine, struct IntelRcsQueue* queue,
    const struct IntelRcsRegisters* regs, unsigned polls);
bool closeIntelBcsEngine(struct IntelRcsEngine* engine, unsigned polls);
/* Cancel a timed-out submission only on this engine's own status page.
 * Success means the engine reset and its TLB invalidation have completed. */
bool cancelIntelBcsCopy(struct IntelRcsEngine* engine, unsigned polls);
bool pollIntelBcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, unsigned polls);
bool releaseIntelBcsQueue(struct IntelRcsQueue* queue);
bool submitIntelBcsCopy(struct IntelRcsEngine* engine, unsigned batch_mapping,
    const struct IntelRcsRegion* upload, const struct IntelBltSurface* src, const struct IntelBltSurface* dst,
    struct IntelBltRect rect, unsigned x, unsigned y, unsigned cpp, unsigned scratch_mapping);
bool submitIntelBcsColor(struct IntelRcsEngine* engine, unsigned batch_mapping,
    const struct IntelRcsRegion* upload, const struct IntelBltSurface* dst,
    struct IntelBltRect rect, unsigned cpp, enum IntelBltColorOp op, uint32_t color);
