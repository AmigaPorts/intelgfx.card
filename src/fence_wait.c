/* SPDX-License-Identifier: MPL-2.0 */
#ifdef __amigaos4__
#ifndef __USE_INLINE__
#define __USE_INLINE__
#endif
#ifndef __NOGLOBALIFACE__
#define __NOGLOBALIFACE__
#endif
#define FENCE_EXEC(card) struct ExecIFace* IExec = (struct ExecIFace*)(card)->exec->MainInterface
#else
#define FENCE_EXEC(card) struct ExecBase* SysBase = (card)->exec
#endif

#include "fence_wait.h"
#include "hardware.h"
#define __NOLIBBASE__
#include <proto/exec.h>

bool beginIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait)
{
    struct ExecBase* SysBase = card->exec;
    // Exec 53.34 predates GetSystemInfo. Never wait with scheduling or interrupts disabled.
    if (!card->frequency || SysBase->TDNestCnt >= 0 || SysBase->IDNestCnt >= 0) {
        return false;
    }

#ifdef __amigaos4__
    FENCE_EXEC(card);
    wait->port = AllocSysObject(ASOT_PORT, NULL);
#else
    wait->port = CreateMsgPort();
#endif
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
    FENCE_EXEC(card);
    wait->timer.tr_time.tv_secs = micros / 1000000;
    wait->timer.tr_time.tv_micro = micros % 1000000;
    wait->timer.tr_node.io_Command = TR_ADDREQUEST;
    SendIO(&wait->timer.tr_node);
}

void stopIntelFenceTimer(struct IntelGraphics* card, struct IntelFenceWait* wait)
{
    FENCE_EXEC(card);
    if (!CheckIO(&wait->timer.tr_node)) {
        AbortIO(&wait->timer.tr_node);
    }
    WaitIO(&wait->timer.tr_node);
}

void endIntelFenceWait(struct IntelGraphics* card, struct IntelFenceWait* wait)
{
    FENCE_EXEC(card);
    if (wait->port) {
#ifdef __amigaos4__
        FreeSysObject(ASOT_PORT, wait->port);
#else
        DeleteMsgPort(wait->port);
#endif
    }
}
