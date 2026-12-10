/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <devices/timer.h>
#include <stdbool.h>

struct IntelGraphics;
struct IntelFenceWait {
    struct MsgPort* port;
    struct timerequest timer;
};

bool beginIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait);
void armIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait, ULONG micros);
void stopIntelFenceTimer(struct IntelGraphics* card, struct IntelFenceWait* wait);
void endIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait);
