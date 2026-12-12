/* SPDX-License-Identifier: MPL-2.0 */
#include "render_queue.h"
#include "blitter_copy.h"

/* Intel Kaby Lake PRM, vol. 2c: RESET_CTRL, GDRST, RTCR, GFX_MODE,
 * HWS_PGA, EXECLIST_STATUS and CTX_SR_CTL. Gen9 force-wake ranges are
 * documented in the Skylake PRM, vol. 13. */
enum {
    CS_RESET = 0xd0,
    GDRST = 0x941c,
    RENDER_TLB = 0x4260,
    CS_MODE = 0x29c,
    CS_HWS = 0x80,
    CS_STATUS = 0x234,
    GT_REQUEST = 0xa188,
    GT_ACK = 0x130044,
    MEDIA_REQUEST = 0xa270,
    MEDIA_ACK = 0x0d88,
    EXECLIST = 1U << 15,
    RENDER_DOMAIN = 1U << 1,
    REQUEST_ON = 0x10001,
    REQUEST_OFF = 0x10000
};

static bool waitBits(const struct IntelRcsRegisters* regs, uint32_t reg, uint32_t mask,
    uint32_t expected, unsigned polls)
{
    while (polls--) {
        uint32_t value = regs->read(regs->owner, reg);
        if (value == UINT32_MAX) {
            return false;
        }
        if ((value & mask) == expected) {
            return true;
        }
    }

    return false;
}

static bool wakeDomain(struct IntelRcsEngine* engine, enum IntelWakeDomain domain, bool* issued, unsigned polls)
{
    struct IntelGraphicsPower* power = engine->power ? engine->power : &engine->private_power;
    return acquireIntelDomain(power, domain, issued, engine->regs, polls);
}

static bool sleepDomain(struct IntelRcsEngine* engine, enum IntelWakeDomain domain, bool* issued, unsigned polls)
{
    struct IntelGraphicsPower* power = engine->power ? engine->power : &engine->private_power;
    return releaseIntelDomain(power, domain, issued, engine->regs, polls);
}

static bool releaseResetPower(struct IntelRcsEngine* engine, unsigned polls, bool closing)
{
    bool media = sleepDomain(engine, INTEL_WAKE_MEDIA, &engine->media_wake, polls);
    if (engine->queue->blitter && !closing) {
        /* BCS register traffic continues to require GT. GDRST alone also
         * needs media and render domains. Drop those once reset is over. */
        return sleepDomain(engine, INTEL_WAKE_RENDER, &engine->render.requested, polls) && media;
    }
    bool gt = sleepDomain(engine, INTEL_WAKE_GT, &engine->gt_wake, polls);
    return media && gt;
}

static bool pristine(const struct IntelRcsRegisters* regs, unsigned base)
{
    static const uint32_t zero_regs[] = {
        CS_MODE, CS_HWS, 0x238, /* Current context ID */
        0x38, 0x3c, 0x34, 0x30 /* Ring start/control/head/tail */
    };

    for (unsigned i = 0; i < sizeof(zero_regs) / sizeof(zero_regs[0]); ++i) {
        if (regs->read(regs->owner, base + zero_regs[i])) {
            return false;
        }
    }

    /* The only defined difference accepted is the empty queue write slot. */
    return !(regs->read(regs->owner, base + CS_STATUS) & ~1U) &&
        regs->read(regs->owner, base + 0x3a0) == 7;
}

static bool resetEngine(struct IntelRcsEngine* engine, unsigned polls)
{
    const struct IntelRcsRegisters* regs = engine->regs;
    bool blitter = engine->queue->blitter;
    unsigned reset = (blitter ? 0x22000 : 0x2000) + CS_RESET;
    unsigned tlb = blitter ? 0x426c : RENDER_TLB;
    /* GDRST lives in a shared render+media register range. Reset only the
     * owned engine. Its TLB invalidation register is in the GT range. */
    if (!wakeDomain(engine, INTEL_WAKE_GT, &engine->gt_wake, polls) ||
        !wakeDomain(engine, INTEL_WAKE_MEDIA, &engine->media_wake, polls) ||
        (blitter && !wakeDomain(engine, INTEL_WAKE_RENDER, &engine->render.requested, polls))) {
        return false;
    }

    if (!engine->reset_requested) {
        if (regs->read(regs->owner, GDRST) || regs->read(regs->owner, reset)) {
            return false;
        }

        engine->reset_requested = true;
        regs->write(regs->owner, reset, REQUEST_ON);
    }
    if (!engine->reset_issued) {
        if (!waitBits(regs, reset, 2, 2, polls)) {
            return false;
        }

        engine->reset_issued = true;
        regs->write(regs->owner, GDRST, blitter ? 1U << 3 : RENDER_DOMAIN);
    }

    if (!waitBits(regs, GDRST, UINT32_MAX, 0, polls) ||
        !waitBits(regs, reset, 3, 0, polls)) {
        return false;
    }

    regs->write(regs->owner, tlb, 1);
    if (!waitBits(regs, tlb, 1, 0, polls)) {
        return false;
    }

    engine->reset_requested = false;
    engine->reset_issued = false;
    return true;
}

static bool closeEngine(struct IntelRcsEngine* engine, unsigned polls)
{
    if (!engine || !polls) {
        return false;
    }
    if (!engine->queue) {
        return true;
    }

    struct IntelRcsQueue* queue = engine->queue;
    const struct IntelRcsRegisters* regs = engine->regs;
    unsigned base = queue->blitter ? 0x22000 : 0x2000;
    unsigned hws_offset = queue->blitter ? INTEL_BCS_QUEUE_BYTES - 4096 : INTEL_RCS_HWS_OFFSET;
    queue->enabled = false;

    if (engine->changed) {
        if (queue->pending && !(queue->blitter ? pollIntelBcsQueue(queue, regs, polls) : pollIntelRcsQueue(queue, regs, polls))) {
            return false;
        }

        uint32_t hws = regs->read(regs->owner, base + CS_HWS);
        if ((hws && hws != queue->storage.ggtt + hws_offset) ||
            (regs->read(regs->owner, base + CS_STATUS) & ((3U << 14) | (7U << 2)))) {
            return false;
        }

        if (!resetEngine(engine, polls)) {
            return false;
        }

        regs->write(regs->owner, base + CS_MODE, (uint32_t)EXECLIST << 16);
        regs->write(regs->owner, base + CS_HWS, 0);
        if (!pristine(regs, base)) {
            return false;
        }

        engine->changed = false;
    } else if (engine->reset_issued) {
        /* A reset timed out before initial setup. Finish that reset and its
         * TLB invalidation; a second write could race the first reset. */
        if (!resetEngine(engine, polls)) {
            return false;
        }
    } else if (engine->reset_requested) {
        regs->write(regs->owner, base + CS_RESET, REQUEST_OFF);
        if (!waitBits(regs, base + CS_RESET, 3, 0, polls)) {
            return false;
        }

        engine->reset_requested = false;
    }

    if (!releaseResetPower(engine, polls, true) || !sleepDomain(engine, INTEL_WAKE_RENDER, &engine->render.requested, polls)) {
        return false;
    }

    queue->pinned = false;
    *engine = (struct IntelRcsEngine){.power = engine->power};
    return true;
}

static bool openEngine(struct IntelRcsEngine* engine, struct IntelRcsQueue* queue,
    const struct IntelRcsRegisters* regs, unsigned polls)
{
    if (!engine || engine->queue || !queue || !queue->storage.cpu || queue->pinned ||
        queue->pending || queue->sequence || queue->storage.bytes < (queue->blitter ? INTEL_BCS_QUEUE_BYTES : INTEL_RCS_QUEUE_BYTES) ||
        !regs || !regs->owner || !regs->read || !regs->write || !polls) {
        return false;
    }

    engine->regs = regs;
    engine->queue = queue;
    queue->pinned = true;

    unsigned base = queue->blitter ? 0x22000 : 0x2000;
    unsigned hws_offset = queue->blitter ? INTEL_BCS_QUEUE_BYTES - 4096 : INTEL_RCS_HWS_OFFSET;
    bool awake = queue->blitter ? wakeDomain(engine, INTEL_WAKE_GT, &engine->gt_wake, polls) :
        wakeDomain(engine, INTEL_WAKE_RENDER, &engine->render.requested, polls);
    if (awake && pristine(regs, base) &&
        resetEngine(engine, polls) && pristine(regs, base)) {
        /* Queue initialization cleared the private global status page. Read it
         * back through the same coherent graphics aperture before publishing. */
        volatile uint32_t* status = queue->storage.cpu + hws_offset / 4;
        if (!status[1023]) {
            uint32_t hws = queue->storage.ggtt + hws_offset;
            engine->changed = true;
            regs->write(regs->owner, base + CS_HWS, hws);
            if (regs->read(regs->owner, base + CS_HWS) == hws) {
                regs->write(regs->owner, base + CS_MODE, ((uint32_t)EXECLIST << 16) | EXECLIST);
                if (regs->read(regs->owner, base + CS_MODE) == EXECLIST && releaseResetPower(engine, polls, false)) {
                    queue->enabled = true;
                    return true;
                }
            }
        }
    }

    closeEngine(engine, polls);
    return false;
}

bool openIntelRcsEngine(struct IntelRcsEngine* engine, struct IntelRcsQueue* queue,
    const struct IntelRcsRegisters* regs, unsigned polls)
{
    return queue && !queue->blitter && openEngine(engine, queue, regs, polls);
}

bool openIntelBcsEngine(struct IntelRcsEngine* engine, struct IntelRcsQueue* queue,
    const struct IntelRcsRegisters* regs, unsigned polls)
{
    return queue && queue->blitter && openEngine(engine, queue, regs, polls);
}

bool closeIntelRcsEngine(struct IntelRcsEngine* engine, unsigned polls)
{
    return engine && (!engine->queue || !engine->queue->blitter) && closeEngine(engine, polls);
}

bool cancelIntelBcsCopy(struct IntelRcsEngine* engine, unsigned polls)
{
    if (!engine || !engine->queue || !engine->queue->blitter || !engine->changed ||
        !engine->queue->pending || !polls) {
        return false;
    }

    struct IntelRcsQueue* queue = engine->queue;
    const struct IntelRcsRegisters* regs = engine->regs;
    if (!engine->reset_requested && regs->read(regs->owner, 0x22000 + CS_HWS) !=
        queue->storage.ggtt + INTEL_BCS_QUEUE_BYTES - 4096) {
        return false;
    }

    queue->enabled = false;
    if (!resetEngine(engine, polls)) {
        return false;
    }
    queue->pending = false;
    return true;
}

bool closeIntelBcsEngine(struct IntelRcsEngine* engine, unsigned polls)
{
    return engine && (!engine->queue || engine->queue->blitter) && closeEngine(engine, polls);
}

bool qualifyIntelKblCache(struct IntelRcsEngine* engine, uint16_t device, uint8_t revision, unsigned polls)
{
    /* 8086:5917 revision 7 is the Kaby Lake GT2 G0 stepping. */
    if (!engine || !engine->queue || engine->queue->blitter || !engine->regs || !engine->render.requested ||
        !engine->queue->enabled || !engine->queue->pinned || engine->queue->sequence ||
        device != 0x5917 || revision != 7 || !polls) {
        return false;
    }

    struct IntelRcsQueue* queue = engine->queue;
    const struct IntelRcsRegisters* regs = engine->regs;
    queue->uncached_mocs = 0;
    /* The outer GFX MOCS registers use GT wake. L3CNTLREG and the two
     * packed LNCF entries use the already-held render wake. */
    uint8_t index = 0;
    if (wakeDomain(engine, INTEL_WAKE_GT, &engine->gt_wake, polls)) {
        uint32_t partition = regs->read(regs->owner, 0x7034);
        uint32_t pair = regs->read(regs->owner, 0xb024);
        if (partition == 0x60000060 && pair != UINT32_MAX) {
            /* 48 URB ways and 48 all-client ways with four 2 KiB banks.
             * Prefer KBL's ordinary uncached slot 3. Firmware may have
             * selected a different policy for either of these slots. */
            for (unsigned slot = 3; slot >= 2; --slot) {
                uint32_t outer = regs->read(regs->owner, 0xc800 + 4 * slot);
                unsigned l3 = (pair >> (16 * (slot & 1))) & 0xffff;
                if (outer != UINT32_MAX && (outer & 0x3803) == 1 && ((l3 >> 4) & 3) == 1) {
                    index = slot;
                    break;
                }
            }
        }
    }

    if (!sleepDomain(engine, INTEL_WAKE_GT, &engine->gt_wake, polls)) {
        return false;
    }
    queue->uncached_mocs = index;
    return index != 0;
}
