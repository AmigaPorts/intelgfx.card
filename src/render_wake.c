/* SPDX-License-Identifier: MPL-2.0 */
#include "render_queue.h"

/* Kaby Lake render force-wake handshake. Only the owner's request bit is
 * modified. Other drivers' or firmware's requests must survive this pair. */
enum {
    RENDER_REQUEST = 0xa278,
    RENDER_ACK = 0x0d84,
    DRIVER_REQUEST = 1U
};

static bool acknowledged(const struct IntelRcsRegisters* regs, bool expected, unsigned polls)
{
    while (polls--) {
        uint32_t ack = regs->read(regs->owner, RENDER_ACK);
        if (ack == UINT32_MAX) {
            break;
        }
        if (!!(ack & DRIVER_REQUEST) == expected) {
            return true;
        }
    }
    return false;
}

bool releaseIntelRenderWake(struct IntelRenderWake* wake, const struct IntelRcsRegisters* regs, unsigned polls)
{
    if (!wake || !regs || !regs->read || !regs->write || !polls) {
        return false;
    }
    if (!wake->requested) {
        return true;
    }

    regs->write(regs->owner, RENDER_REQUEST, DRIVER_REQUEST << 16);
    if (!acknowledged(regs, false, polls)) {
        return false;
    }

    wake->requested = false;
    return true;
}

bool acquireIntelRenderWake(struct IntelRenderWake* wake, const struct IntelRcsRegisters* regs, unsigned polls)
{
    if (!wake || wake->requested || !regs || !regs->read || !regs->write || !polls) {
        return false;
    }

    uint32_t ack = regs->read(regs->owner, RENDER_ACK);
    if (ack & DRIVER_REQUEST) {
        return false;
    }

    wake->requested = true;
    regs->write(regs->owner, RENDER_REQUEST, DRIVER_REQUEST << 16 | DRIVER_REQUEST);
    if (acknowledged(regs, true, polls)) {
        return true;
    }

    /* Even an unacknowledged write can subsequently take effect. On a
     * failed cleanup retain ownership so the caller can retry the release. */
    releaseIntelRenderWake(wake, regs, polls);
    return false;
}
