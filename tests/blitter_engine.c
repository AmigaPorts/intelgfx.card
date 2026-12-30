/* SPDX-License-Identifier: MPL-2.0 */
#include "blitter_fixture.h"
#include "render_memory.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { printf("BCS failure at line %d\n", __LINE__); return 20; } } while (0)

struct Device {
    uint32_t gt, render, media, mode, hws, status, reset, gdrst;
    uint32_t status_ptr, event, context, elsp[4];
    unsigned writes, resets, invalidates;
    bool invalid_access, stuck_reset;
    const struct IntelRcsRegion* workspace;
    enum { GOOD, DROP_COPY, CORRUPT_PADDING, STALL, CANCEL } fault;
};

static uint32_t readReg(void* user, uint32_t reg)
{
    struct Device* d = user;
    if (reg == 0x130044) return d->gt;
    if (reg == 0x0d84) return d->render;
    if (reg == 0x0d88) return d->media;
    if (!(d->gt & 1)) d->invalid_access = true;
    if (reg >= 0x22370 && reg < 0x223a0) {
        if ((reg - 0x22370) / 8 != (d->status_ptr & 7)) d->invalid_access = true;
        return reg & 4 ? d->context : d->event;
    }
    switch (reg) {
    case 0x941c:
        if (!(d->render & d->media & 1)) d->invalid_access = true;
        return d->gdrst;
    case 0x220d0: return d->reset;
    case 0x426c: return 0;
    case 0x22234: return d->status;
    case 0x223a0: return d->status_ptr;
    case 0x2229c: return d->mode;
    case 0x22080: return d->hws;
    case 0x22238: case 0x22030: case 0x22034: case 0x22038: case 0x2203c: return 0;
    default: d->invalid_access = true; return UINT32_MAX;
    }
}

/* Decode the bytes submitted by the test card, independently of its expected
 * pixel pattern. The model translates the test PPGTT into its private pages. */
static bool executeCopy(struct Device* d, const uint32_t* cmd)
{
    uint32_t opcode = intelGpuWord(cmd[0]);
    uint32_t control = intelGpuWord(cmd[1]);
    unsigned depth = control >> 24;
    unsigned cpp = depth == 3 ? 4 : depth + 1;
    unsigned src_pitch = intelGpuWord(cmd[7]), dst_pitch = control & 0xffff;
    unsigned src = intelGpuWord(cmd[8]), dst = intelGpuWord(cmd[4]);
    unsigned src_xy = intelGpuWord(cmd[6]), dst_xy = intelGpuWord(cmd[2]), ends = intelGpuWord(cmd[3]);
    unsigned sx = src_xy & 0xffff, sy = src_xy >> 16;
    unsigned dx = dst_xy & 0xffff, dy = dst_xy >> 16;

    if ((depth != 0 && depth != 1 && depth != 3) || opcode != (cpp == 4 ? 0x54f00008U : 0x54c00008U) ||
        cmd[9] || cmd[5] || src < 0x11000 || src >= 0x14000 || dst < 0x12000 || dst >= 0x14000 ||
        dx >= (ends & 0xffff) || dy >= (ends >> 16) || (control & 0x00ff0000) != 0x00cc0000) {
        return false;
    }

    unsigned rows = (ends >> 16) - dy;
    unsigned bytes = ((ends & 0xffff) - dx) * cpp;
    unsigned from = (src & 4095) + sy * src_pitch + sx * cpp;
    unsigned to = (dst & 4095) + dy * dst_pitch + dx * cpp;
    if (!src_pitch || !dst_pitch || src_pitch > 4096 || dst_pitch > 4096 || rows > 32 ||
        bytes > 4096 || from + (rows - 1) * src_pitch + bytes > 4096 ||
        to + (rows - 1) * dst_pitch + bytes > 4096) {
        return false;
    }

    bool same_grid = src == dst && src_pitch == dst_pitch;
    if (!same_grid && (src >> 12) == (dst >> 12)) {
        for (unsigned source_row = 0; source_row < rows; ++source_row) {
            unsigned source_start = from + source_row * src_pitch;

            for (unsigned target_row = 0; target_row < rows; ++target_row) {
                unsigned target_start = to + target_row * dst_pitch;

                if (source_start < target_start + bytes && target_start < source_start + bytes) {
                    return false;
                }
            }
        }
    }

    const uint8_t* command = (const uint8_t*)d->workspace->cpu + INTEL_BCS_QUEUE_BYTES + 4 * 4096;
    const uint8_t* source = command + ((src & ~4095U) - 0x10000) + from;
    uint8_t* target = (uint8_t*)command + ((dst & ~4095U) - 0x10000) + to;
    if (d->fault != DROP_COPY) {
        for (unsigned i = 0; i < rows; ++i) {
            unsigned row = same_grid && sy < dy ? rows - 1 - i : i;
            memmove(target + row * dst_pitch, source + row * src_pitch, bytes);
        }
    }
    return true;
}

static void executeBatch(struct Device* d)
{
    if (d->fault == STALL || d->fault == CANCEL) {
        return;
    }
    uint32_t* base = (uint32_t*)d->workspace->cpu;
    unsigned tail = intelGpuWord(base[1024 + 7]);
    const uint32_t* ring = base + 3 * 1024 + ((tail + 4096 - 64) & 4095) / 4;
    const uint32_t* cmd = base + INTEL_BCS_QUEUE_BYTES / 4 + 4 * 1024;
    if (d->elsp[0] || d->elsp[1] || !d->elsp[2] || d->elsp[3] != (d->workspace->ggtt | 0x119U) ||
        intelGpuWord(ring[0]) != 0x18800101 || intelGpuWord(ring[1]) != 0x10000 || ring[2] ||
        intelGpuWord(ring[4]) != 0x13004003 || intelGpuWord(ring[5]) != d->workspace->ggtt + 4 * 4096 + 4 ||
        ring[6] || !executeCopy(d, cmd)) {
        d->invalid_access = true;
        return;
    }
    cmd += 10;
    if (intelGpuWord(*cmd) == 0x13000003) {
        if (cmd[1] || cmd[2] || cmd[3] || cmd[4] || !executeCopy(d, cmd + 5)) {
            d->invalid_access = true;
            return;
        }
        cmd += 15;
    }
    if (intelGpuWord(*cmd) != 0x05000000) {
        d->invalid_access = true;
        return;
    }

    if (d->fault == CORRUPT_PADDING) {
        base[INTEL_BLT_PROBE_BYTES / 4 - 1] ^= 1;
    }
    base[4096] = ring[7];
    base[4097] = ring[8];
    base[1024 + 5] = intelGpuWord(tail);
    d->context = d->elsp[2];
    d->event = 0x18;
    d->status_ptr = (d->status_ptr & 0x700) | ((d->writes / 4 - 1) % 6);
}

static void writeReg(void* user, uint32_t reg, uint32_t value)
{
    struct Device* d = user;
    if (reg == 0xa278 || reg == 0xa270 || reg == 0xa188) {
        uint32_t* ack = reg == 0xa278 ? &d->render : reg == 0xa270 ? &d->media : &d->gt;
        if ((value & ~1U) != 0x10000) d->invalid_access = true;
        *ack = (*ack & ~1U) | (value & 1);
        return;
    }
    if (!(d->gt & 1)) d->invalid_access = true;
    switch (reg) {
    case 0x220d0:
        if (value != 0x10001 && value != 0x10000) d->invalid_access = true;
        d->reset = (value & 1) ? 3 : 0;
        break;
    case 0x941c:
        if (value != 8 || d->reset != 3 || !(d->render & d->media & 1)) d->invalid_access = true;
        ++d->resets;
        if (d->stuck_reset) {
            d->gdrst = 8;
        } else {
            d->gdrst = d->reset = 0;
            d->status_ptr = 7;
        }
        break;
    case 0x426c:
        if (value != 1 || d->gdrst || d->reset) d->invalid_access = true;
        ++d->invalidates;
        break;
    case 0x22080:
        if (!d->invalidates || (value & 4095)) d->invalid_access = true;
        d->hws = value;
        break;
    case 0x2229c:
        if ((value & ~0x8000U) != 0x80000000U) d->invalid_access = true;
        d->mode = value & 0x8000;
        break;
    case 0x22230:
        if (!d->hws || !d->mode) d->invalid_access = true;
        d->elsp[d->writes++ % 4] = value;
        if (d->workspace && !(d->writes % 4)) {
            executeBatch(d);
        }
        break;
    case 0x223a0:
        if (value != (0x07000000U | (d->status_ptr & 7) << 8)) d->invalid_access = true;
        d->status_ptr = (d->status_ptr & 7) | (value & 0x700);
        break;
    default: d->invalid_access = true;
    }
}

static int testBoardCopies(void)
{
    _Alignas(4) static uint32_t payload[INTEL_BLT_PROBE_BYTES / 4 + 2];
    const unsigned end = sizeof(payload) / sizeof(*payload) - 1;
    payload[0] = 0x958db710;
    payload[end] = 0xd42941ce;
    struct IntelRcsRegion workspace = {payload + 1, 0x310000, 0x3200000, INTEL_BLT_PROBE_BYTES};
    struct IntelRcsMapping maps[4];

    for (unsigned fault = GOOD; fault <= CANCEL; ++fault) {
        struct IntelRcsQueue queue = {0};
        struct IntelRcsEngine engine = {0};
        struct IntelFixtureReport report = {0};
        struct Device device = {.status_ptr = 7, .status = 1, .workspace = &workspace, .fault = fault};
        const struct IntelRcsRegisters regs = {&device, readReg, writeReg};

        --workspace.bytes;
        verifyIntelBcsFixture(&queue, &engine, &regs, maps, &workspace, 3, &report);
        CHECK(!device.writes && !queue.storage.cpu && report.step == INTEL_FIXTURE_BCS);
        ++workspace.bytes;
        verifyIntelBcsFixture(&queue, &engine, &regs, maps, &workspace, 3, &report);
        CHECK(!device.invalid_access && queue.pinned && queue.enabled);
        if (fault == GOOD) {
            CHECK(report.step == INTEL_FIXTURE_COMPLETE && report.sequence == 12 &&
                report.checked == 36864 && !report.wrong && device.writes == 48);
        } else if (fault == CANCEL) {
            CHECK(queue.pending && queue.enabled && !report.sequence);
            ++device.hws;
            CHECK(!cancelIntelBcsCopy(&engine, 3) && queue.pending && queue.enabled);
            --device.hws;
            device.stuck_reset = true;
            CHECK(!cancelIntelBcsCopy(&engine, 3) && queue.pending && !queue.enabled);
            unsigned resets = device.resets;
            device.stuck_reset = false;
            device.gdrst = device.reset = 0;
            CHECK(cancelIntelBcsCopy(&engine, 3) && !queue.pending && !queue.enabled);
            CHECK(device.resets == resets);
        } else if (fault == STALL) {
            CHECK(!report.checked && !report.sequence && queue.pending);
            CHECK(!closeIntelBcsEngine(&engine, 3) && !releaseIntelBcsQueue(&queue));
            device.fault = GOOD;
            executeBatch(&device);
        } else {
            CHECK(report.step == INTEL_FIXTURE_DIRECT && report.sequence == 1 &&
                report.checked == 3072 && report.wrong);
        }
        CHECK(closeIntelBcsEngine(&engine, 3) && releaseIntelBcsQueue(&queue) &&
            !device.gt && !device.render && !device.media && !device.mode && !device.hws);
        CHECK(payload[0] == 0x958db710 && payload[end] == 0xd42941ce);
    }

    puts("P96 blitter probe model: 12 copy passes and 36864 VRAM words verified; "
        "short workspace, missing copy, corrupt guard and pending-fence recovery exercised");
    return 0;
}

int main(void)
{
    _Alignas(4) static uint32_t backing[INTEL_BCS_QUEUE_BYTES / 4 + 2], tree[4096], batch[1024];
    const struct IntelRcsRegion region = {backing + 1, 0x310000, 0x2100000, INTEL_BCS_QUEUE_BYTES};
    const struct IntelRcsRegion tables = {tree, 0x350000, UINT64_C(0x230000000), sizeof(tree)};
    const struct IntelRcsRegion upload = {batch, 0x360000, 0x2600000, sizeof(batch)};
    const struct IntelRcsMapping maps[] = {
        {0x100010000ULL, upload.physical, 4096, false}, {0x100011000ULL, 0x2601000, 4096, true},
        {0x100012000ULL, 0x2602000, 4096, true}
    };
    const struct IntelBltSurface source = {1, 64, 128, 24, 16}, dest = {2, 0, 128, 24, 16};
    const struct IntelBltRect rect = {1, 2, 9, 7};
    struct IntelRcsQueue q = {0};
    struct IntelRcsEngine engine = {0};
    struct Device d = {.gt = 128, .media = 128, .render = 128, .status_ptr = 7, .status = 1};
    const struct IntelRcsRegisters regs = {&d, readReg, writeReg};

    backing[0] = 0xfeed9876;
    backing[INTEL_BCS_QUEUE_BYTES / 4 + 1] = 0xa5432bad;
    CHECK(initIntelBcsQueue(&q, &region, &tables, maps, 3, 5));
    CHECK(!openIntelRcsEngine(&engine, &q, &regs, 3));
    volatile uint32_t* image = region.cpu + 1024;
    CHECK(intelGpuWord(image[1]) == 0x11001015 && intelGpuWord(image[9]) == 0x313000);
    CHECK(intelGpuWord(image[32]) == 0x11001011 && intelGpuWord(image[48]) == 2);
    CHECK(intelGpuWord(image[50]) == 0x30000000 && intelGpuWord(image[63]) == 0x05000000);

    uint32_t* foreign[] = {&d.gt, &d.render, &d.media, &d.hws};
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t saved = *foreign[i];
        *foreign[i] |= 1;
        CHECK(!openIntelBcsEngine(&engine, &q, &regs, 3));
        CHECK(!engine.queue && !q.pinned && !d.resets && *foreign[i] == (saved | 1));
        *foreign[i] = saved;
    }
    d.stuck_reset = true;
    CHECK(!openIntelBcsEngine(&engine, &q, &regs, 3) && q.pinned && d.resets == 1);
    CHECK(!closeIntelBcsEngine(&engine, 3) && !releaseIntelBcsQueue(&q));
    d.stuck_reset = false;
    d.gdrst = d.reset = 0;
    CHECK(closeIntelBcsEngine(&engine, 3) && !q.pinned && d.resets == 1);

    CHECK(openIntelBcsEngine(&engine, &q, &regs, 3));
    CHECK(d.gt == 129 && d.render == 128 && d.media == 128 && d.hws == 0x315000 && d.mode == 0x8000);
    CHECK(!releaseIntelBcsQueue(&q) && !closeIntelRcsEngine(&engine, 1));
    struct IntelRcsRegion foreign_upload = upload;
    foreign_upload.physical += 4096;
    CHECK(!submitIntelBcsCopy(&engine, 0, &foreign_upload, &source, &dest, rect, 3, 3, 4, 2));
    CHECK(!submitIntelBcsColor(&engine, 0, &foreign_upload, &dest, rect, 4, INTEL_BLT_FILL, 0x7b29c56e));
    CHECK(!submitIntelBcsColor(&engine, 1, &upload, &dest, rect, 4, INTEL_BLT_FILL, 0x7b29c56e));

    for (unsigned i = 0; i < 130; ++i) {
        unsigned tail = q.tail, sequence = i + 1;
        bool overlap = i % 2;
        const struct IntelBltSurface* to = overlap ? &source : &dest;
        _Alignas(4) uint32_t expected[26];
        size_t length = encodeIntelBcsCopy(maps, 3, &source, to, rect, 3, 3, 4, 2, expected, 26);
        CHECK(length == 11U);
        CHECK(submitIntelBcsCopy(&engine, 0, &upload, &source, to, rect, 3, 3, 4, 2));
        CHECK(!memcmp(batch, expected, length * 4) && q.pending && q.sequence == sequence);
        CHECK(d.writes == sequence * 4 && !d.elsp[0] && !d.elsp[1] && d.elsp[2] == 5 && d.elsp[3] == 0x310119);

        const volatile uint32_t* ring = region.cpu + 3 * 1024 + tail / 4;
        const uint32_t golden[16] = {0x18800101, 0x10000, 1, 0, 0x13004003, 0x314004, 0, sequence, ~sequence};
        for (unsigned j = 0; j < 16; ++j) CHECK(intelGpuWord(ring[j]) == golden[j]);
        CHECK(!submitIntelBcsCopy(&engine, 0, &upload, &source, &dest, rect, 1, 2, 4, 2));
        CHECK(!submitIntelBcsColor(&engine, 0, &upload, &dest, rect, 4, INTEL_BLT_FILL, 0x7b29c56e));
        CHECK(!memcmp(batch, expected, length * 4));
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        volatile uint32_t* fence = region.cpu + 4096;
        fence[0] = intelGpuWord(sequence);
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        fence[1] = intelGpuWord(~sequence);
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        image[5] = intelGpuWord(q.tail);
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        d.status_ptr = (d.status_ptr & 0x700) | (i % 6);
        d.event = 0x18;
        d.context = 6;
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        d.context = 5;
        d.event = 1;
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        d.event = 0x18;
        d.status = 4;
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        d.status = 1;
        d.hws += 4096;
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        d.hws -= 4096;
        CHECK(pollIntelBcsQueue(&q, &regs, 2) && !q.pending && q.initial_state == INTEL_CONTEXT_SAVED);
        CHECK(intelGpuWord(image[3]) == 0x90008);
    }

    const enum IntelBltColorOp ops[] = {INTEL_BLT_FILL, INTEL_BLT_INVERT};
    for (unsigned i = 0; i < 2; ++i) {
        _Alignas(4) uint32_t expected_color[8];
        CHECK(encodeIntelBcsColor(maps, 3, &dest, rect, 4, ops[i], 0x7b29c56e, expected_color, 8) == 8);
        CHECK(submitIntelBcsColor(&engine, 0, &upload, &dest, rect, 4, ops[i], 0x7b29c56e));
        CHECK(q.pending && q.sequence == 131 + i && !memcmp(batch, expected_color, sizeof(expected_color)));
        CHECK(!submitIntelBcsColor(&engine, 0, &upload, &dest, rect, 4, ops[i], 0));
        CHECK(!memcmp(batch, expected_color, sizeof(expected_color)));
        CHECK(!pollIntelBcsQueue(&q, &regs, 2));
        // A close request disables new submissions even while the last
        // command is still pending. Exercise teardown only on the last one.
        if (ops[i] == INTEL_BLT_INVERT) {
            CHECK(!closeIntelBcsEngine(&engine, 2) && !q.enabled && q.pinned && !releaseIntelBcsQueue(&q));
        }

        region.cpu[4096] = intelGpuWord(q.sequence);
        region.cpu[4097] = intelGpuWord(~q.sequence);
        image[5] = intelGpuWord(q.tail);
        d.status_ptr = (d.status_ptr & 0x700) | (4 + i);
        CHECK(pollIntelBcsQueue(&q, &regs, 2) && !q.pending);
    }

    d.hws += 4096;
    CHECK(!closeIntelBcsEngine(&engine, 3) && q.pinned && d.resets == 2);
    d.hws -= 4096;
    CHECK(closeIntelBcsEngine(&engine, 3) && !q.pinned && !d.invalid_access);
    CHECK(!d.hws && !d.mode && d.resets == 3 && d.invalidates == 3);
    CHECK(d.gt == 128 && d.render == 128 && d.media == 128);
    CHECK(backing[0] == 0xfeed9876 && backing[INTEL_BCS_QUEUE_BYTES / 4 + 1] == 0xa5432bad);
    CHECK(releaseIntelBcsQueue(&q));
    puts("BCS register model: 130 direct/overlapping copy submissions, ring/CSB wrap, "
        "GGTT fences, foreign ownership and reset recovery passed");
    puts("BCS fill and inversion submission: upload ownership, pending-command protection and retirement passed");
    return testBoardCopies();
}
