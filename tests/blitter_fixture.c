/* SPDX-License-Identifier: MPL-2.0 */
#include "blitter_fixture.h"
#include "render_memory.h"

enum { COMMAND, SOURCE, DESTINATION, SCRATCH, MAP_COUNT };
enum { PAGE = 4096, WIDTH = 28, HEIGHT = 24, COPY_WIDTH = 13, COPY_HEIGHT = 7 };

struct CopyCase {
    struct IntelBltSurface from, to;
    struct IntelBltRect rect;
    unsigned x, y;
    bool staged;
};

static uint8_t seedByte(unsigned plane, unsigned offset)
{
    return (uint8_t)((offset * 13 + 19 * plane) ^ (offset >> 3) ^ (offset >> 8));
}

static uint8_t copiedByte(unsigned plane, unsigned byte, unsigned cpp, const struct CopyCase* c)
{
    /* Independent snapshot of the pre-blit source. Byte positions outside
     * the destination/scratch rectangles retain their distinct initial pattern. */
    unsigned pitch, base;

    if (plane == DESTINATION) {
        pitch = c->to.pitch;
        base = c->to.offset + c->y * pitch + c->x * cpp;
    } else if (c->staged && plane == SCRATCH) {
        pitch = (c->rect.width * cpp + 63) & ~63U;
        base = 0;
    } else {
        return seedByte(plane, byte);
    }

    if (byte >= base) {
        unsigned n = byte - base;
        unsigned row = n / pitch;
        unsigned column = n % pitch;
        if (row < c->rect.height && column < c->rect.width * cpp) {
            unsigned src = c->from.offset + (c->rect.y + row) * c->from.pitch + c->rect.x * cpp;
            return seedByte(c->from.mapping, src + column);
        }
    }
    return seedByte(plane, byte);
}

static void seedPixels(const struct IntelRcsRegion* pages)
{
    for (unsigned plane = SOURCE; plane <= SCRATCH; ++plane) {
        for (unsigned i = 0; i < PAGE; i += 4) {
            uint32_t value = 0;
            for (unsigned b = 0; b < 4; ++b) {
                value |= (uint32_t)seedByte(plane, i + b) << (8 * b);
            }
            pages[plane].cpu[i / 4] = intelGpuWord(value);
        }
    }
}

static void checkPixels(const struct IntelRcsRegion* pages, unsigned cpp, const struct CopyCase* c,
    struct IntelFixtureReport* report)
{
    for (unsigned plane = SOURCE; plane <= SCRATCH; ++plane) {
        for (unsigned i = 0; i < PAGE; i += 4) {
            uint32_t expected = 0;
            for (unsigned b = 0; b < 4; ++b) {
                expected |= (uint32_t)copiedByte(plane, i + b, cpp, c) << (8 * b);
            }
            ++report->checked;
            if (intelGpuWord(pages[plane].cpu[i / 4]) != expected) {
                ++report->wrong;
            }
        }
    }
}

void verifyIntelBcsFixture(struct IntelRcsQueue* queue, struct IntelRcsEngine* engine,
    const struct IntelRcsRegisters* regs, struct IntelRcsMapping maps[4],
    const struct IntelRcsRegion* all, unsigned polls, struct IntelFixtureReport* report)
{
    report->step = INTEL_FIXTURE_BCS;
    if (!queue || queue->storage.cpu || !engine || engine->queue || !maps || !regs || !regs->owner ||
        !regs->read || !regs->write || !all || !all->cpu || !polls || ((uintptr_t)all->cpu & 3) ||
        (all->ggtt & 4095) || (all->physical & 4095) || all->bytes < INTEL_BLT_PROBE_BYTES ||
        all->ggtt > (UINT64_C(1) << 32) - INTEL_BLT_PROBE_BYTES ||
        all->physical > (UINT64_C(1) << 39) - INTEL_BLT_PROBE_BYTES) {
        return;
    }

    struct IntelRcsRegion tables = {all->cpu + INTEL_BCS_QUEUE_BYTES / 4,
        all->ggtt + INTEL_BCS_QUEUE_BYTES, all->physical + INTEL_BCS_QUEUE_BYTES, 4 * PAGE};
    struct IntelRcsRegion pages[MAP_COUNT];
    for (unsigned i = 0; i < MAP_COUNT; ++i) {
        unsigned offset = INTEL_BCS_QUEUE_BYTES + (4 + i) * PAGE;
        pages[i] = (struct IntelRcsRegion){all->cpu + offset / 4, all->ggtt + offset, all->physical + offset, PAGE};
        maps[i] = (struct IntelRcsMapping){0x10000 + i * PAGE, pages[i].physical, PAGE, i >= DESTINATION};
    }
    if (!initIntelBcsQueue(queue, all, &tables, maps, MAP_COUNT, 1) ||
        !openIntelBcsEngine(engine, queue, regs, polls)) {
        return;
    }

    static const struct CopyCase copies[] = {
        {{SOURCE, 64, 128, WIDTH, HEIGHT}, {DESTINATION, 128, 120, WIDTH, HEIGHT},
            {3, 4, COPY_WIDTH, COPY_HEIGHT}, 5, 6, false},
        {{DESTINATION, 128, 120, WIDTH, HEIGHT}, {DESTINATION, 128, 120, WIDTH, HEIGHT},
            {3, 4, COPY_WIDTH, COPY_HEIGHT}, 5, 6, false},
        {{DESTINATION, 128, 120, WIDTH, HEIGHT}, {DESTINATION, 128, 124, WIDTH, HEIGHT},
            {3, 4, COPY_WIDTH, COPY_HEIGHT}, 5, 6, true},
        {{DESTINATION, 64, 128, WIDTH, HEIGHT}, {DESTINATION, 128, 128, WIDTH, HEIGHT},
            {0, 4, 4, COPY_HEIGHT}, 22, 6, false},
    };

    for (unsigned cpp = 1; cpp <= 4; cpp *= 2) {
        for (unsigned pass = 0; pass < sizeof(copies) / sizeof(copies[0]); ++pass) {
            const struct CopyCase* c = &copies[pass];
            report->step = c->staged ? INTEL_FIXTURE_OVERLAP : INTEL_FIXTURE_DIRECT;
            seedPixels(pages);
            if (!submitIntelBcsCopy(engine, COMMAND, &pages[COMMAND], &c->from, &c->to,
                    c->rect, c->x, c->y, cpp, SCRATCH) || !pollIntelBcsQueue(queue, regs, polls)) {
                return;
            }

            report->sequence = queue->sequence;
            checkPixels(pages, cpp, c, report);
            if (report->wrong) {
                return;
            }
        }
    }
    report->step = INTEL_FIXTURE_COMPLETE;
}
