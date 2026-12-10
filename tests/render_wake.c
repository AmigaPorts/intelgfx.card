/* SPDX-License-Identifier: MPL-2.0 */
#include "render_queue.h"

struct Power {
    uint32_t request, ack;
    unsigned reads, writes, lag;
    bool broken, stuck, wrong_register;
};

static uint32_t readAck(void* owner, uint32_t reg)
{
    struct Power* power = owner;
    if (reg != 0x0d84) {
        power->wrong_register = true;
    }
    ++power->reads;
    if (power->broken) {
        return UINT32_MAX;
    }
    if (!power->stuck && !power->lag) {
        power->ack = power->request;
    } else if (power->lag) {
        --power->lag;
    }
    return power->ack;
}

static void writeRequest(void* owner, uint32_t reg, uint32_t value)
{
    struct Power* power = owner;
    if (reg != 0xa278 || (value != 0x00010000U && value != 0x00010001U)) {
        power->wrong_register = true;
    }
    ++power->writes;
    if (!power->broken) {
        uint32_t mask = value >> 16;
        power->request = (power->request & ~mask) | (value & mask);
    }
}

int testIntelRcsWake(void)
{
    struct Power power = {.ack = 0x80, .request = 0x80, .lag = 5};
    struct IntelRcsRegisters regs = {&power, readAck, writeRequest};
    struct IntelRenderWake wake = {0};

    if (!acquireIntelRenderWake(&wake, &regs, 20) || !wake.requested ||
        acquireIntelRenderWake(&wake, &regs, 20) || power.request != 0x81 || power.writes != 1) {
        return 0;
    }
    power.lag = 3;
    if (releaseIntelRenderWake(&wake, &regs, 1) || !wake.requested ||
        !releaseIntelRenderWake(&wake, &regs, 10) || wake.requested || power.ack != 0x80 || power.request != 0x80) {
        return 0;
    }

    power.ack = power.request = 0x81;
    unsigned previous_writes = power.writes;
    if (acquireIntelRenderWake(&wake, &regs, 1) || power.writes != previous_writes) {
        return 0;
    }
    power.ack = power.request = 0x80;
    power.stuck = true;
    if (acquireIntelRenderWake(&wake, &regs, 4) || wake.requested ||
        power.request != 0x80 || power.writes != previous_writes + 2) {
        return 0;
    }
    power.stuck = false;
    if (!acquireIntelRenderWake(&wake, &regs, 2)) {
        return 0;
    }
    power.broken = true;
    if (releaseIntelRenderWake(&wake, &regs, 2) || !wake.requested) {
        return 0;
    }
    power.broken = false;
    return releaseIntelRenderWake(&wake, &regs, 2) && !wake.requested &&
        !power.wrong_register && power.ack == 0x80;
}
