/* SPDX-License-Identifier: MPL-2.0 */
#include "blitter_copy.h"
#include "render_memory.h"

/* Intel Kaby Lake PRM, vol. 2a, XY_SRC_COPY_BLT pp.1325-1327,
 * BlitterCS MI_FLUSH_DW pp.993-995; vol.11, pp.28-29. */
struct BltPlane {
    uint64_t address, physical;
    uint32_t bytes, pitch, x_offset;
};

static bool plane(const struct IntelRcsMapping* maps, unsigned count, const struct IntelBltSurface* s,
    unsigned cpp, bool write, struct BltPlane* result)
{
    if (!s || s->mapping >= count || !s->width || !s->height || !s->pitch ||
        s->offset % cpp || (s->pitch & 3) || s->pitch > INT16_MAX || s->width > s->pitch / cpp) {
        return false;
    }

    const struct IntelRcsMapping* m = &maps[s->mapping];
    uint64_t bytes = (uint64_t)s->pitch * (s->height - 1) + s->width * cpp;
    if ((write && !m->writable) || s->offset > m->bytes || bytes > m->bytes - s->offset) {
        return false;
    }

    // P96 bitmaps can start inside a cache line. Adjust the hardware X
    // coordinate independently of the bitmap's width and physical bounds.
    unsigned leading = s->offset & 63;
    *result = (struct BltPlane){m->address + s->offset - leading, m->physical + s->offset,
        bytes, s->pitch, leading / cpp};
    return true;
}

static bool overlap(const struct BltPlane* a, const struct BltPlane* b)
{
    /* Distinct VAs can refer to the same stolen-memory pages. */
    return a->physical < b->physical + b->bytes && b->physical < a->physical + a->bytes;
}

static bool fits(const struct IntelBltSurface* surface, const struct BltPlane* plane, unsigned x, unsigned y,
    unsigned width, unsigned height)
{
    return x < surface->width && y < surface->height && width <= surface->width - x && height <= surface->height - y &&
        x + plane->x_offset + width <= INT16_MAX && y <= INT16_MAX && height <= INT16_MAX - y;
}

static bool rectanglesOverlap(const struct BltPlane* from, const struct BltPlane* to,
    struct IntelBltRect rect, unsigned x, unsigned y, unsigned cpp)
{
    unsigned row_bytes = rect.width * cpp;
    uint64_t source = from->physical + rect.y * from->pitch + rect.x * cpp;
    uint64_t dest = to->physical + y * to->pitch + x * cpp;
    uint64_t distance = dest >= source ? dest - source : source - dest;
    unsigned first_pitch = dest >= source ? from->pitch : to->pitch;
    unsigned first_span = (rect.height - 1) * first_pitch + row_bytes;

    if (distance >= first_span) {
        return false;
    }
    if (from->pitch != to->pitch) {
        return true;
    }

    // Equal pitches repeat the same column displacement. Check both the
    // preceding source row and the following row when the view is displaced.
    unsigned column = (uint32_t)distance % first_pitch;
    return column < row_bytes || first_pitch - column < row_bytes;
}

static uint32_t* copy(uint32_t* w, const struct BltPlane* src, const struct BltPlane* dst, struct IntelBltRect r,
    unsigned x, unsigned y, unsigned cpp)
{
    /* Byte masks are defined only at 32 bpp. Positive linear pitches are
     * measured in bytes. 0xcc is the source-copy ternary raster operation. */
    unsigned depth = cpp == 4 ? 3 : cpp == 2 ? 1 : 0;
    x += dst->x_offset;
    r.x += src->x_offset;
    *w++ = intelGpuWord(0x54c00008U | (cpp == 4 ? 3U << 20 : 0));
    *w++ = intelGpuWord(depth << 24 | 0xcc0000U | dst->pitch);
    *w++ = intelGpuWord(y << 16 | x);
    *w++ = intelGpuWord((y + r.height) << 16 | (x + r.width));
    *w++ = intelGpuWord((uint32_t)dst->address);
    *w++ = intelGpuWord(dst->address >> 32);
    *w++ = intelGpuWord(r.y << 16 | r.x);
    *w++ = intelGpuWord(src->pitch);
    *w++ = intelGpuWord((uint32_t)src->address);
    *w++ = intelGpuWord(src->address >> 32);
    return w;
}

size_t encodeIntelBcsCopy(const struct IntelRcsMapping* maps, unsigned count,
    const struct IntelBltSurface* src, const struct IntelBltSurface* dst, struct IntelBltRect r,
    unsigned x, unsigned y, unsigned cpp, unsigned scratch_mapping, uint32_t* words, size_t capacity)
{
    struct BltPlane from, to, temp;
    if (!words || ((uintptr_t)words & 3) || (cpp != 1 && cpp != 2 && cpp != 4) || !r.width || !r.height ||
        !sizeIntelRcsTables(maps, count) || !plane(maps, count, src, cpp, false, &from) ||
        !plane(maps, count, dst, cpp, true, &to) || !fits(src, &from, r.x, r.y, r.width, r.height) ||
        !fits(dst, &to, x, y, r.width, r.height)) {
        return 0;
    }

    // XY_SRC_COPY_BLT chooses X and Y traversal from the coordinates when
    // the GPU bases match (KBL PRM vol. 2a, p. 1325). Both views must also
    // use the same rows after accounting for the 64-byte base alignment.
    bool same_rows = from.pitch == to.pitch && from.x_offset + r.x + r.width <= from.pitch / cpp &&
        to.x_offset + x + r.width <= to.pitch / cpp;
    bool stage = !(same_rows && from.address == to.address) && rectanglesOverlap(&from, &to, r, x, y, cpp);

    if (stage && same_rows && src->mapping == dst->mapping) {
        // A clipped view can start several rows into the same allocation.
        // Express that displacement in Y so the engine still sees one base.
        bool source_later = from.address > to.address;
        uint32_t distance = source_later ? from.address - to.address : to.address - from.address;
        unsigned rows = distance / from.pitch;
        unsigned later_y = source_later ? r.y : y;

        if (rows * from.pitch == distance && rows <= INT16_MAX - r.height - later_y) {
            if (source_later) {
                from.address = to.address;
                r.y += rows;
            } else {
                to.address = from.address;
                y += rows;
            }
            stage = false;
        }
    }

    size_t needed = stage ? 26 : 11;
    if (capacity < needed) {
        return 0;
    }

    if (stage) {
        // Different address or stride views can alias without the engine
        // detecting it. Preserve an independent snapshot for these copies.
        const struct IntelBltSurface scratch = {
            .mapping = scratch_mapping, .pitch = (r.width * cpp + 63) & ~63U, .width = r.width, .height = r.height
        };
        if (!plane(maps, count, &scratch, cpp, true, &temp) || overlap(&from, &temp) || overlap(&to, &temp)) {
            return 0;
        }
    }

    uint32_t* w = words;
    if (stage) {
        w = copy(w, &from, &temp, r, 0, 0, cpp);
        *w++ = intelGpuWord(0x13000003); /* MI_FLUSH_DW: no post-sync store in an unprivileged batch. */
        for (unsigned i = 0; i < 4; ++i) {
            *w++ = 0;
        }
        r.x = r.y = 0;
        w = copy(w, &temp, &to, r, x, y, cpp);
    } else {
        w = copy(w, &from, &to, r, x, y, cpp);
    }
    *w = intelGpuWord(0x05000000); /* MI_BATCH_BUFFER_END */
    return needed;
}

size_t encodeIntelBcsColor(const struct IntelRcsMapping* maps, unsigned count,
    const struct IntelBltSurface* dst, struct IntelBltRect rect, unsigned cpp,
    enum IntelBltColorOp op, uint32_t color, uint32_t* words, size_t capacity)
{
    struct BltPlane to;
    if (!words || ((uintptr_t)words & 3) || capacity < 8 ||
        (op != INTEL_BLT_FILL && op != INTEL_BLT_INVERT) ||
        (cpp != 1 && cpp != 2 && cpp != 4) || !rect.width || !rect.height ||
        !sizeIntelRcsTables(maps, count) || !plane(maps, count, dst, cpp, true, &to) ||
        !fits(dst, &to, rect.x, rect.y, rect.width, rect.height)) {
        return 0;
    }

    /* KBL PRM vol. 2a pp.1270-1271, XY_COLOR_BLT. ROP 0xf0 copies the
     * pattern, 0x55 complements the destination. At 32 bpp bit 20 enables
     * RGB writes and bit 21 enables alpha writes. */
    bool invert = op == INTEL_BLT_INVERT;
    unsigned channels = cpp == 4 ? (invert ? 1 : 3) : 0;
    unsigned rop = invert ? 0x55 : 0xf0;
    unsigned depth = cpp == 4 ? 3 : cpp == 2 ? 1 : 0;
    unsigned x = rect.x + to.x_offset;

    if (invert) {
        color = 0;
    }

    words[0] = intelGpuWord(0x54000005U | (channels << 20));
    words[1] = intelGpuWord(depth << 24 | rop << 16 | to.pitch);
    words[2] = intelGpuWord(rect.y << 16 | x);
    words[3] = intelGpuWord((rect.y + rect.height) << 16 | (x + rect.width));
    words[4] = intelGpuWord((uint32_t)to.address);
    words[5] = intelGpuWord(to.address >> 32);
    words[6] = intelGpuWord(cpp == 1 ? color & 255 : cpp == 2 ? color & 65535 : color);
    words[7] = intelGpuWord(0x05000000); /* MI_BATCH_BUFFER_END */
    return 8;
}

size_t encodeIntelBcsFence(const struct IntelRcsRegion* completion, uint32_t offset, uint32_t sequence,
    uint32_t* words, size_t capacity)
{
    if (!completion || !completion->cpu || !words || capacity < 5 || !sequence ||
        (((uintptr_t)words | (uintptr_t)completion->cpu) & 3) || ((completion->ggtt | offset) & 7) ||
        offset > completion->bytes || completion->bytes - offset < 8 ||
        (uint64_t)completion->ggtt + completion->bytes > (UINT64_C(1) << 32)) {
        return 0;
    }

    uint32_t address = completion->ggtt + offset;
    /* KBL PRM 2a p.995 forbids QWord stores when address bit 5 is set. */
    if (address & 32) {
        return 0;
    }

    words[0] = intelGpuWord(0x13004003); /* MI_FLUSH_DW, write immediate QWord */
    words[1] = intelGpuWord(address | 4); /* GGTT selection */
    words[2] = 0;
    words[3] = intelGpuWord(sequence);
    words[4] = intelGpuWord(~sequence);
    return 5;
}
