/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <exec/execbase.h>
#include <stdbool.h>

struct IntelRenderService {
#ifdef __amigaos4__
    struct Task* task;
#else
    struct Task task;
    ULONG stack[2048];
#endif
    struct Task* waiter;
    ULONG reply_signal, work_signal;
    struct ExecBase* exec;
    void* owner;
    bool (*advance)(void* owner);
    bool active;
    volatile bool stop;
};

/* The serialized board owner starts/stops at task level without holding the
 * render queue's semaphore. advance() takes that semaphore itself. It returns
 * true while more device progress is due. Idle service performs no timer I/O. */
bool startIntelRenderService(struct IntelRenderService* service, struct ExecBase* exec,
    void* owner, bool (*advance)(void* owner));
void notifyIntelRenderService(struct IntelRenderService* service);
bool stopIntelRenderService(struct IntelRenderService* service);
