/* SPDX-License-Identifier: MPL-2.0 */
#include "render_probe.h"
#include "render_memory.h"
#include <stdio.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { printf("RCS engine failed at line %d\n", __LINE__); return 0; } } while (0)

struct Device {
    uint32_t render, media, gt, rcs_reset, gdrst, tlb;
    uint32_t mode, hws, status, id, start, ctl, head, tail, csb;
    unsigned resets, invalidations, mode_writes, hws_writes;
    bool invalid_access, busy_reset, hold_ready, hold_tlb, drop_mode;
    struct IntelRcsProbe* probe;
    uint32_t* workspace;
    unsigned elsp_writes, fail_copy;
};

static uint32_t readReg(void* user, uint32_t reg)
{
    struct Device* d = user;
    if (reg == 0x0d84) return d->render;
    if (reg == 0x0d88) return d->media;
    if (reg == 0x130044) return d->gt;
    if (!(d->render & 1)) d->invalid_access = true;
    switch (reg) {
    case 0x20d0: return d->rcs_reset;
    case 0x941c: return d->gdrst;
    case 0x4260: return d->tlb;
    case 0x229c: return d->mode;
    case 0x2080: return d->hws;
    case 0x2234: return d->status;
    case 0x2238: return d->id;
    case 0x2038: return d->start;
    case 0x203c: return d->ctl;
    case 0x2034: return d->head;
    case 0x2030: return d->tail;
    case 0x23a0: return d->csb;
    case 0x2370: return 0x18;
    case 0x2374: return 1;
    default: d->invalid_access = true; return UINT32_MAX;
    }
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
    if (!(d->render & 1)) d->invalid_access = true;
    switch (reg) {
    case 0x20d0:
        if ((value & ~1U) != 0x10000) d->invalid_access = true;
        d->rcs_reset = !(value & 1) ? 0 : d->hold_ready ? 1 : 3;
        break;
    case 0x941c:
        if (value != 2 || d->rcs_reset != 3 || !(d->media & d->gt & 1)) d->invalid_access = true;
        ++d->resets;
        if (d->busy_reset) {
            d->gdrst = 2;
        } else {
            d->gdrst = d->rcs_reset = d->id = d->start = d->ctl = d->head = d->tail = 0;
            d->csb = 7;
        }
        break;
    case 0x4260:
        if (value != 1 || !(d->gt & 1) || d->gdrst || d->rcs_reset) d->invalid_access = true;
        d->tlb = d->hold_tlb;
        ++d->invalidations;
        break;
    case 0x2230:
        if (!d->probe || !d->workspace || !d->hws || d->mode != 0x8000) {
            d->invalid_access = true;
            break;
        }
        if (++d->elsp_writes == 4) {
            const struct IntelRcsQueue* q = &d->probe->queue;
            uint32_t* cmd = d->workspace + (INTEL_RCS_QUEUE_BYTES + 4 * 4096) / 4;
            uint32_t* dst = cmd + 1024;
            if (value != (q->storage.ggtt | 0x119U) ||
                intelGpuWord(cmd[0]) != 0x17000003 || intelGpuWord(cmd[1]) != 0x11084 ||
                intelGpuWord(cmd[2]) || intelGpuWord(cmd[3]) != 0x1101c || intelGpuWord(cmd[4]) ||
                intelGpuWord(cmd[5]) != 0x05000000 || !q->pending) {
                d->invalid_access = true;
            }
            if (d->fail_copy != 1) dst[33] = dst[7];
            if (d->fail_copy == 2) dst[32] = 0;
            d->workspace[24 * 1024] = intelGpuWord(q->sequence);
            d->workspace[24 * 1024 + 1] = intelGpuWord(~q->sequence);
            d->workspace[1024 + 5] = intelGpuWord(q->tail);
            d->csb = 0;
        }
        break;
    case 0x23a0:
        if (value != 0x07000000) d->invalid_access = true;
        break;
    case 0x2080:
        if ((value & 4095) || !d->invalidations || d->tlb) d->invalid_access = true;
        d->hws = value;
        ++d->hws_writes;
        break;
    case 0x229c:
        if ((value & ~0x8000U) != 0x80000000U || !d->invalidations ||
            ((value & 0x8000) && !d->hws)) d->invalid_access = true;
        if (!d->drop_mode) d->mode = value & 0x8000;
        ++d->mode_writes;
        break;
    default: d->invalid_access = true;
    }
}

int testIntelRcsEngine(void)
{
    static uint32_t storage[INTEL_RCS_QUEUE_BYTES / 4];
    struct IntelRcsQueue queue = {.storage = {storage, 0x7700000, 0x33100000, sizeof(storage)}};
    struct IntelRcsEngine engine = {0};
    struct Device d = {.csb = 7, .status = 1, .media = 128, .gt = 128, .render = 128};
    struct IntelRcsRegisters regs = {&d, readReg, writeReg};

    uint32_t* foreign[] = {&d.hws, &d.mode, &d.status, &d.id, &d.start, &d.ctl, &d.head, &d.tail, &d.csb,
        &d.gdrst, &d.rcs_reset};
    for (unsigned i = 0; i < sizeof(foreign) / sizeof(foreign[0]); ++i) {
        uint32_t old = *foreign[i];
        *foreign[i] = 0x10;
        CHECK(!openIntelRcsEngine(&engine, &queue, &regs, 3));
        CHECK(!engine.queue && !queue.pinned && d.render == 128 && !d.resets && !d.mode_writes);
        CHECK(*foreign[i] == 0x10 && !d.invalid_access);
        *foreign[i] = old;
    }

    d.media |= 1;
    CHECK(!openIntelRcsEngine(&engine, &queue, &regs, 3));
    CHECK(d.media == 129 && d.gt == 128 && d.render == 128 && !d.resets);
    d.media = 128;
    d.hold_ready = true;
    CHECK(!openIntelRcsEngine(&engine, &queue, &regs, 3));
    CHECK(!engine.queue && !d.rcs_reset && !d.resets && !d.hws_writes);
    d.hold_ready = false;

    d.busy_reset = true;
    CHECK(!openIntelRcsEngine(&engine, &queue, &regs, 3));
    CHECK(engine.queue && queue.pinned && !queue.enabled && d.resets == 1);
    CHECK(!closeIntelRcsEngine(&engine, 3) && d.resets == 1);
    CHECK(!releaseIntelRcsQueue(&queue, &regs, 3));
    d.busy_reset = false;
    d.gdrst = d.rcs_reset = 0;
    CHECK(closeIntelRcsEngine(&engine, 3) && !queue.pinned && d.resets == 1);

    d.hold_tlb = true;
    CHECK(!openIntelRcsEngine(&engine, &queue, &regs, 3));
    CHECK(engine.queue && queue.pinned && d.resets == 2 && !d.hws_writes);
    d.hold_tlb = false;
    CHECK(closeIntelRcsEngine(&engine, 3) && !queue.pinned && d.resets == 2);

    d.drop_mode = true;
    CHECK(!openIntelRcsEngine(&engine, &queue, &regs, 3));
    CHECK(!engine.queue && !queue.pinned && !d.hws && !d.mode && d.resets == 4);
    d.drop_mode = false;

    CHECK(openIntelRcsEngine(&engine, &queue, &regs, 3));
    CHECK(queue.pinned && queue.enabled && !d.invalid_access);
    CHECK(d.mode == 0x8000 && d.hws == 0x7700000 + INTEL_RCS_HWS_OFFSET);
    CHECK(d.render == 129 && d.media == 128 && d.gt == 128 && d.resets == 5);
    CHECK(!openIntelRcsEngine(&engine, &queue, &regs, 3));
    CHECK(!releaseIntelRcsQueue(&queue, &regs, 1));
    queue.pending = true;
    CHECK(!closeIntelRcsEngine(&engine, 1) && queue.pinned && !queue.enabled && d.resets == 5);
    queue.pending = false;
    d.status = 4;
    CHECK(!closeIntelRcsEngine(&engine, 1) && d.resets == 5);
    d.status = 1;
    d.hws += 4096;
    CHECK(!closeIntelRcsEngine(&engine, 1) && d.resets == 5);
    d.hws -= 4096;
    CHECK(closeIntelRcsEngine(&engine, 3));
    CHECK(d.resets == 6 && !queue.pinned && !queue.enabled && !d.hws && !d.mode && !d.invalid_access);
    CHECK(d.render == 128 && d.gt == 128 && d.media == 128);
    CHECK(closeIntelRcsEngine(&engine, 3) && releaseIntelRcsQueue(&queue, &regs, 3));
    static uint32_t backing[INTEL_RCS_PROBE_BYTES / 4 + 2];
    struct IntelRcsRegion region = {backing + 1, 0x810000, 0x14000000, INTEL_RCS_PROBE_BYTES};
    struct IntelRcsProbe probe = {.regs = regs};
    backing[0] = 0x778899aa;
    backing[INTEL_RCS_PROBE_BYTES / 4 + 1] = 0x11223344;
    for (unsigned fail = 0; fail < 3; ++fail) {
        d = (struct Device){.csb = 7, .status = 1, .probe = &probe, .workspace = backing + 1, .fail_copy = fail};
        CHECK(verifyIntelRcsCopy(&probe, &region, 3) == (fail ? INTEL_RCS_PROBE_FAILED : INTEL_RCS_PROBE_PASSED));
        CHECK(!d.invalid_access && d.elsp_writes == 4 && d.resets == 2 && !d.hws && !d.mode);
        CHECK(!probe.queue.storage.cpu && !probe.engine.queue);
        CHECK(backing[0] == 0x778899aa && backing[INTEL_RCS_PROBE_BYTES / 4 + 1] == 0x11223344);
    }
    puts("RCS scheduler ownership, bounded reset, status-page lifetime and guarded private copy passed");
    return 1;
}
