/* SPDX-License-Identifier: MPL-2.0 */
#include "fence_wait.h"
#include "hardware.h"
#define __NOLIBBASE__
#include <proto/exec.h>

bool beginIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait)
{
    struct ExecBase* SysBase = card->exec;
    if (!card->frequency || SysBase->TDNestCnt >= 0 || SysBase->IDNestCnt >= 0) {
        return false;
    }

    wait->port = CreateMsgPort();
    if (!wait->port) {
        return false;
    }

    wait->timer.tr_node.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    wait->timer.tr_node.io_Message.mn_Length = sizeof(wait->timer);
    wait->timer.tr_node.io_Message.mn_ReplyPort = wait->port;
    wait->timer.tr_node.io_Device = card->clock.tr_node.io_Device;
    wait->timer.tr_node.io_Unit = card->clock.tr_node.io_Unit;
    return true;
}

void armIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait, ULONG micros)
{
    struct ExecBase* SysBase = card->exec;
    wait->timer.tr_time.tv_secs = micros / 1000000;
    wait->timer.tr_time.tv_micro = micros % 1000000;
    wait->timer.tr_node.io_Command = TR_ADDREQUEST;
    SendIO(&wait->timer.tr_node);
}

void stopIntelFenceTimer(struct IntelGraphics* card, struct IntelFenceWait* wait)
{
    struct ExecBase* SysBase = card->exec;
    if (!CheckIO(&wait->timer.tr_node)) {
        AbortIO(&wait->timer.tr_node);
    }
    WaitIO(&wait->timer.tr_node);
}

void endIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait)
{
    struct ExecBase* SysBase = card->exec;
    if (wait->port) {
        DeleteMsgPort(wait->port);
    }
}
