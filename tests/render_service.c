/* SPDX-License-Identifier: MPL-2.0 */
// Build IntelRenderServiceTest for 68k. For a native OS4 test without the
// 68k card or Picasso96 SDK, run these commands from the project root.
// ppc-amigaos-gcc -mcrt=newlib -Os -ffreestanding -fno-builtin -msdata=none -Iinclude/private -c src/render_service.c
// ppc-amigaos-gcc -mcrt=newlib -Os -D__USE_INLINE__ -Iinclude/private tests/render_service.c render_service.o -o Test
#include "render_service.h"
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>

static struct IntelRenderService service;

struct Probe {
    struct Task* creator;
    struct Task* volatile worker;
    volatile unsigned calls;
    volatile unsigned target;
    volatile bool wrong_task;
};

static bool advance(void* owner)
{
    struct Probe* probe = owner;
    struct Task* current = FindTask(NULL);

    if (current == probe->creator || (probe->worker && probe->worker != current)) {
        probe->wrong_task = true;
    }

    probe->worker = current;
    return ++probe->calls < probe->target;
}

static bool reached(struct Probe* probe, unsigned count)
{
    for (unsigned tick = 0; tick < 100 && probe->calls < count; ++tick) {
        Delay(1);
    }

    return probe->calls >= count && !probe->wrong_task;
}

static bool exercise(struct Probe* probe)
{
    if (startIntelRenderService(&service, (struct ExecBase*)SysBase, probe, advance)) {
        return false;
    }

    // One notification must keep the queue moving until it becomes idle.
    probe->target = 6;
    notifyIntelRenderService(&service);
    if (!reached(probe, 6)) {
        return false;
    }

    Delay(2);
    if (probe->calls != 6) {
        return false;
    }

    probe->target = 7;
    notifyIntelRenderService(&service);
    if (!reached(probe, 7) || probe->calls != 7) {
        return false;
    }

    // Leave the timer running when the owner requests shutdown.
    probe->target = ~0U;
    notifyIntelRenderService(&service);
    return reached(probe, 10);
}

int main(void)
{
    struct ExecBase* exec = (struct ExecBase*)SysBase;
    struct Probe probe = {0};

    if (startIntelRenderService(&service, exec, &probe, NULL) || !stopIntelRenderService(&service)) {
        return 20;
    }

    for (unsigned cycle = 0; cycle < 8; ++cycle) {
        probe = (struct Probe){.creator = FindTask(NULL)};
        if (!startIntelRenderService(&service, exec, &probe, advance)) {
            printf("Service start failed on cycle %u\n", cycle);
            return 20;
        }

        bool ok = exercise(&probe);
        bool stopped = stopIntelRenderService(&service);
        unsigned calls = probe.calls;
        notifyIntelRenderService(&service);
        Delay(1);
        if (!ok || !stopped || service.active || service.exec || probe.calls != calls || probe.wrong_task) {
            printf("Service lifecycle failed on cycle %u after %u callbacks\n", cycle, calls);
            return 20;
        }
    }

    puts("8 render service cycles passed with timer progress, idle wakeup and busy shutdown");
    return 0;
}
