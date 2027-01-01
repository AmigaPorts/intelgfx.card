/* SPDX-License-Identifier: MPL-2.0 */
#ifdef __amigaos4__
#ifndef __NOGLOBALIFACE__
#define __NOGLOBALIFACE__
#endif
#ifndef __USE_INLINE__
#define __USE_INLINE__
#endif
#ifndef __USE_OLD_TIMEVAL__
#define __USE_OLD_TIMEVAL__
#endif
#endif

#include "render_service.h"
#include <devices/timer.h>
#define __NOLIBBASE__
#include <proto/exec.h>

// Bind Exec calls locally. The card has no C runtime to initialize IExec.
#ifdef __amigaos4__
#define SERVICE_EXEC(s) struct ExecIFace* IExec = (struct ExecIFace*)(s)->exec->MainInterface
#define SERVICE_TASK(s) ((s)->task)

static void renderServiceTask(struct IntelRenderService* s)
#else
#define SERVICE_EXEC(s) struct ExecBase* SysBase = (s)->exec
#define SERVICE_TASK(s) (&(s)->task)

static void renderServiceTask(void)
#endif
{
#ifdef __amigaos4__
    SERVICE_EXEC(s);
    struct MsgPort* port = AllocSysObject(ASOT_PORT, NULL);
#else
    struct ExecBase* SysBase = *(struct ExecBase**)4;
    struct IntelRenderService* s = FindTask(NULL)->tc_UserData;
    struct MsgPort* port = CreateMsgPort();
#endif
    struct timerequest* timer = NULL;
    BYTE work = AllocSignal(-1);
    bool opened = false, armed = false;

    if (port && work >= 0) {
#ifdef __amigaos4__
        const struct TagItem tags[] = {
            {ASOIOR_Size, sizeof(*timer)}, {ASOIOR_ReplyPort, (ULONG)port}, {TAG_DONE, 0}};
        timer = AllocSysObject(ASOT_IOREQUEST, tags);
#else
        timer = (struct timerequest*)CreateIORequest(port, sizeof(*timer));
#endif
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
#ifdef __amigaos4__
        FreeSysObject(ASOT_IOREQUEST, timer);
#else
        DeleteIORequest(&timer->tr_node);
#endif
    }
    if (work >= 0) {
        FreeSignal(work);
    }
    if (port) {
#ifdef __amigaos4__
        FreeSysObject(ASOT_PORT, port);
#else
        DeleteMsgPort(port);
#endif
    }

    // The requester can release the service and its code after the reply.
    // Finish removing this task before the requester resumes.
    Forbid();
    s->active = false;
    Signal(s->waiter, s->reply_signal);
    RemTask(NULL);
}

static BYTE prepareReply(struct IntelRenderService* s)
{
    SERVICE_EXEC(s);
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

#ifdef __amigaos4__
    SERVICE_EXEC(s);
    const struct TagItem tags[] = {{AT_Param1, (ULONG)s}, {TAG_DONE, 0}};
    s->task = CreateTask("intelgfx render completion", 0, renderServiceTask, 16384, tags);
    bool started = s->task != NULL;
#else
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
    bool started = AddTask(&s->task, (APTR)renderServiceTask, NULL) != NULL;
#endif
    if (started) {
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
        SERVICE_EXEC(s);
        Signal(SERVICE_TASK(s), s->work_signal);
    }
}

bool stopIntelRenderService(struct IntelRenderService* s)
{
    if (!s || !s->active) {
        return s && !s->exec;
    }
    SERVICE_EXEC(s);
    BYTE bit = prepareReply(s);
    if (bit < 0) {
        return false;
    }
    s->stop = true;
    Signal(SERVICE_TASK(s), s->work_signal);
    Wait(s->reply_signal);
    FreeSignal(bit);
    *s = (struct IntelRenderService){0};
    return true;
}
