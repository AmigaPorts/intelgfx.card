/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"

// Kaby Lake PRM, volume 2c part 2, SBLC_PWM_CTL1 and SBLC_PWM_CTL2.
enum { SBLC_PWM_CTL1 = 0xc8250, SBLC_PWM_CTL2 = 0xc8254 };

LONG intelBacklight(struct IntelGraphics* card, LONG percent)
{
    struct IntelPanelTiming timing;
    ULONG control, data;

    // Leave power, polarity and the firmware-selected period alone. Do not
    // try to start an inactive panel or take over a disabled PWM output.
    if (percent < 0 || percent > 100 || !readIntelPanelTiming(card, &timing) ||
        !readIntelDisplay(card, SBLC_PWM_CTL1, &control) || control == ~0UL || !(control & (1UL << 31)) ||
        !readIntelDisplay(card, SBLC_PWM_CTL2, &data) || data == ~0UL) {
        return -1;
    }

    ULONG period = data >> 16;
    ULONG duty = data & 0xffff;
    if (!duty || duty > period) {
        return -1;
    }

    if (percent) {
        ULONG target = (period * percent + 50) / 100;
        if (!target) {
            target = 1;
        }

        if (target != duty) {
            ULONG current;
            if (!readIntelDisplay(card, SBLC_PWM_CTL1, &current) || current != control ||
                !readIntelDisplay(card, SBLC_PWM_CTL2, &current) || current != data) {
                return -1;
            }

            ULONG next = (period << 16) | target;
            writeIntelDisplay(card, SBLC_PWM_CTL2, next);
            if (!readIntelDisplay(card, SBLC_PWM_CTL2, &current) || current != next) {
                return -1;
            }
            duty = target;
        }
    }

    ULONG level = (duty * 100 + period / 2) / period;
    return level ? (LONG)level : 1;
}
