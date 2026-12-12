/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

struct IntelRcsRegisters;

enum IntelWakeDomain { INTEL_WAKE_RENDER, INTEL_WAKE_GT, INTEL_WAKE_MEDIA, INTEL_WAKE_COUNT };

/* The exclusive PCI owner serializes render and blitter engine operations
 * with the same board semaphore. A held lease belongs to exactly one engine.
 * Closing the last reference can be retried if the hardware ACK is late. */
struct IntelDomainPower {
    unsigned users;
    bool releasing;
};

struct IntelGraphicsPower {
    struct IntelDomainPower domain[INTEL_WAKE_COUNT];
};

bool acquireIntelDomain(struct IntelGraphicsPower* power, enum IntelWakeDomain domain, bool* held,
    const struct IntelRcsRegisters* regs, unsigned polls);
bool releaseIntelDomain(struct IntelGraphicsPower* power, enum IntelWakeDomain domain, bool* held,
    const struct IntelRcsRegisters* regs, unsigned polls);
