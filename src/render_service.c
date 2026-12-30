/* SPDX-License-Identifier: MPL-2.0 */
#include "render_service.h"
#include <devices/timer.h>
#define __NOLIBBASE__
#include <proto/exec.h>

static void renderServiceTask(void)
{
    struct ExecBase* SysBase = *(struct ExecBase**)4;
    struct IntelRenderService* s = FindTask(NULL)->tc_UserData;
    struct MsgPort* port = CreateMsgPort();
    struct timerequest* timer = NULL;
    BYTE work = AllocSignal(-1);
    bool opened = false, armed = false;
    if (port && work >= 0) {
        timer = (struct timerequest*)CreateIORequest(port, sizeof(*timer));
        opened = timer && !OpenDevice(TIMERNAME, UNIT_MICROHZ, &timer->tr_node, 0);
    }

    if (opened) {
        ULONG timer_signal = 1UL << port->mp_SigBit;
        s->work_signal = 1UL << work;
        s->active = true;
        Signal(s->waiter, s->reply_signal);
        ULONG delay = 250;
        while (!s->stop) {
            Wait(s->work_signal | timer_signal);
            if (armed && CheckIO(&timer->tr_node)) {
                WaitIO(&timer->tr_node);
                armed = false;
            }
            if (s->stop) {
                break;
            }

            bool pending = s->advance(s->owner);
            if (!pending) {
                delay = 250;
                if (armed) {
                    AbortIO(&timer->tr_node);
                    WaitIO(&timer->tr_node);
                    armed = false;
                }
            } else if (!armed) {
                // Short batches can retire well before a millisecond.
                // Back off while the queue stays busy.
                timer->tr_node.io_Command = TR_ADDREQUEST;
                timer->tr_time.tv_secs = 0;
                timer->tr_time.tv_micro = delay;
                SendIO(&timer->tr_node);
                armed = true;
                if (delay < 1000) {
                    delay *= 2;
                }
            }
        }
        if (armed) {
            AbortIO(&timer->tr_node);
            WaitIO(&timer->tr_node);
        }
        CloseDevice(&timer->tr_node);
    }
    if (timer) {
        DeleteIORequest(&timer->tr_node);
    }
    if (work >= 0) {
        FreeSignal(work);
    }
    if (port) {
        DeleteMsgPort(port);
    }

    /* The board owns the Task and stack. Do not let the requester reuse
     * those bytes until Exec has actually removed this task. */
    Forbid();
    s->active = false;
    Signal(s->waiter, s->reply_signal);
    RemTask(NULL);
}

static BYTE prepareReply(struct IntelRenderService* s)
{
    struct ExecBase* SysBase = s->exec;
    BYTE bit = AllocSignal(-1);
    if (bit >= 0) {
        s->reply_signal = 1UL << bit;
        s->waiter = FindTask(NULL);
        SetSignal(0, s->reply_signal);
    }
    return bit;
}

bool startIntelRenderService(struct IntelRenderService* s, struct ExecBase* SysBase,
    void* owner, bool (*advance)(void*))
{
    if (!s || s->exec || !SysBase || !owner || !advance) {
        return false;
    }
    s->exec = SysBase;
    BYTE bit = prepareReply(s);
    if (bit < 0) {
        s->exec = NULL;
        return false;
    }
    s->owner = owner;
    s->advance = advance;
    s->task.tc_UserData = s;
    s->task.tc_Node.ln_Name = "intelgfx render completion";
    s->task.tc_Node.ln_Type = NT_TASK;
    s->task.tc_SPLower = &s->stack[0];
    s->task.tc_SPUpper = s->stack + sizeof(s->stack) / sizeof(*s->stack);
    s->task.tc_SPReg = s->task.tc_SPUpper;
    struct List* list = &s->task.tc_MemEntry;
    list->lh_Head = (struct Node*)&list->lh_Tail;
    list->lh_Tail = NULL;
    list->lh_TailPred = (struct Node*)&list->lh_Head;
    if (AddTask(&s->task, (APTR)renderServiceTask, NULL)) {
        Wait(s->reply_signal);
    }
    FreeSignal(bit);
    s->waiter = NULL;
    if (!s->active) {
        *s = (struct IntelRenderService){0};
        return false;
    }
    return true;
}

void notifyIntelRenderService(struct IntelRenderService* s)
{
    if (s && s->active && !s->stop) {
        struct ExecBase* SysBase = s->exec;
        Signal(&s->task, s->work_signal);
    }
}

bool stopIntelRenderService(struct IntelRenderService* s)
{
    if (!s || !s->active) {
        return s && !s->exec;
    }
    struct ExecBase* SysBase = s->exec;
    BYTE bit = prepareReply(s);
    if (bit < 0) {
        return false;
    }
    s->stop = true;
    Signal(&s->task, s->work_signal);
    Wait(s->reply_signal);
    FreeSignal(bit);
    *s = (struct IntelRenderService){0};
    return true;
}
