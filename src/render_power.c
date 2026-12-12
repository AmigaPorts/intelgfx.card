/* SPDX-License-Identifier: MPL-2.0 */
#include "render_power.h"
#include "render_queue.h"
#include <limits.h>

static const struct { uint32_t request, ack; } registers[] = {
    [INTEL_WAKE_RENDER] = {0xa278, 0x0d84},
    [INTEL_WAKE_GT] = {0xa188, 0x130044},
    [INTEL_WAKE_MEDIA] = {0xa270, 0x0d88}
};

static bool waitAck(const struct IntelRcsRegisters* regs, uint32_t ack, bool on, unsigned polls)
{
    while (polls--) {
        uint32_t value = regs->read(regs->owner, ack);
        if (value == UINT32_MAX) {
            return false;
        }
        if (!!(value & 1U) == on) {
            return true;
        }
    }

    return false;
}

bool acquireIntelDomain(struct IntelGraphicsPower* power, enum IntelWakeDomain domain, bool* held,
    const struct IntelRcsRegisters* regs, unsigned polls)
{
    if (!power || (unsigned)domain >= INTEL_WAKE_COUNT || !held || !regs || !regs->owner ||
        !regs->read || !regs->write || !polls) {
        return false;
    }

    struct IntelDomainPower* d = &power->domain[domain];
    if (d->releasing || (!*held && d->users == UINT_MAX)) {
        return false;
    }

    if (!d->users) {
        if (*held || regs->read(regs->owner, registers[domain].ack) & 1U) {
            return false;
        }
        /* An unacknowledged request can still take effect. Its caller owns
         * cleanup even when the handshake has not completed. */
        ++d->users;
        *held = true;
        regs->write(regs->owner, registers[domain].request, 0x10001);
    }

    if (!waitAck(regs, registers[domain].ack, true, polls)) {
        return false;
    }
    if (!*held) {
        ++d->users;
        *held = true;
    }
    return true;
}

bool releaseIntelDomain(struct IntelGraphicsPower* power, enum IntelWakeDomain domain, bool* held,
    const struct IntelRcsRegisters* regs, unsigned polls)
{
    if (!power || (unsigned)domain >= INTEL_WAKE_COUNT || !held || !regs || !regs->owner ||
        !regs->read || !regs->write || !polls) {
        return false;
    }
    if (!*held) {
        return true;
    }

    struct IntelDomainPower* d = &power->domain[domain];
    if (!d->users) {
        return false;
    }
    if (d->users == 1) {
        if (!d->releasing) {
            d->releasing = true;
            regs->write(regs->owner, registers[domain].request, 0x10000);
        }
        if (!waitAck(regs, registers[domain].ack, false, polls)) {
            return false;
        }
        d->releasing = false;
    }
    --d->users;
    *held = false;
    return true;
}
