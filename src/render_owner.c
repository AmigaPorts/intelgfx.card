/* SPDX-License-Identifier: MPL-2.0 */
#include "render_owner.h"
#include "render_context.h"
#include "scanout.h"
#include "fence_wait.h"
#include "hardware.h"
#include <boardinfo.h>
#define __NOLIBBASE__
#include <proto/pcie.h>
#include <proto/exec.h>

struct IntelTicketWaiter {
    struct IntelTicketWaiter* next;
    struct Task* task;
    uint64_t ticket;
    ULONG signal;
};

static bool outstanding(enum IntelDrawStatus status)
{
    return status == INTEL_DRAW_QUEUED || status == INTEL_DRAW_SUBMITTED;
}

/* The worker and public entry points share this semaphore. This worker
 * never takes BoardLock or calls into a client task's bitmap semaphore. */
static bool advanceRenderer(void* arg)
{
    struct IntelRenderOwner* o = arg;
    struct ExecBase* SysBase = o->service.exec;
    ObtainSemaphore(&o->lock);
    if (!serviceIntelDraws(&o->streams)) {
        loseIntelDrawStreams(&o->streams);
    }
    for (struct IntelTicketWaiter* w = o->waiters; w; w = w->next) {
        if (w->signal && !outstanding(statusIntelDraw(&o->streams, w->ticket))) {
            Signal(w->task, w->signal);
            w->signal = 0;
        }
    }

    bool pending = o->streams.running;
    ReleaseSemaphore(&o->lock);
    return pending;
}

bool closeIntelRenderOwner(struct IntelRenderOwner* o, unsigned polls)
{
    if (!o || !polls) {
        return false;
    }
    if (o->ready) {
        /* Final close excludes new frontend calls. Check the worker's
         * retirement state under the same lock used by its timer task. */
        struct ExecBase* SysBase = o->service.exec;
        ObtainSemaphore(&o->lock);
        sealIntelDraws(&o->streams);
        unsigned attempts = polls;
        while (o->streams.used && attempts--) {
            if (!serviceIntelDraws(&o->streams)) {
                loseIntelDrawStreams(&o->streams);
            }
        }
        bool drained = !o->streams.used;
        ReleaseSemaphore(&o->lock);
        if (!drained) {
            return false;
        }
        if (!stopIntelRenderService(&o->service)) {
            return false;
        }
        o->ready = false;
    }
    if (!closeIntelRcsEngine(&o->engine, polls) ||
        !releaseIntelRcsQueue(&o->queue, &o->regs, polls)) {
        return false;
    }

    if (o->allocation) {
        o->board->FreeCardMem(o->board, o->allocation);
    }
    /* Exec and P96 own no remaining references after this point. */
    unsigned char* data = (unsigned char*)o;
    for (size_t i = 0; i < sizeof(*o); ++i) {
        data[i] = 0;
    }
    return true;
}

bool openIntelRenderOwner(struct IntelRenderOwner* o, struct IntelGraphics* hw,
    const struct IntelScanout* fb, struct BoardInfo* board, const struct IntelUploadBudget* budget,
    const struct IntelRcsRegion* vertices, unsigned polls)
{
    if (!o || o->board || !hw || !hw->frequency || !hw->pci || !hw->device || !hw->exec || !fb || !board || !budget || !polls ||
        !board->AllocCardMem || !board->FreeCardMem || !fb->memory ||
        (void*)fb->memory != board->MemoryBase || fb->memory_size != board->MemorySize ||
        !bindIntelRcsRegisters(hw, &o->regs)) {
        return false;
    }

    struct Library* PCIEBase = hw->pci;
    uint16_t command = pci_read_config_word(4, hw->device);
    uint8_t revision = pci_read_config_byte(8, hw->device);
    if (command == 0xffff || (command & 6) != 6 || hw->device->device != 0x5917 || revision != 7) {
        return false;
    }

    if (fb->memory_size < 4096) {
        return false;
    }
    uint32_t needed = sizeIntelRenderWorkspace(budget, fb->memory_size, vertices != NULL);
    if (!needed || needed > fb->memory_size - 4095) {
        return false;
    }

    o->allocation = board->AllocCardMem(board, needed + 4095, FALSE, FALSE, 0, NULL, RGBFB_NONE);
    if (!o->allocation) {
        return false;
    }
    o->board = board;
    o->hardware = hw;
    o->engine.power = &hw->power;

    struct IntelRcsRegion region;
    struct IntelRenderWorkspace* w = &o->workspace;
    if (locateIntelRcsRegion(hw, fb, o->allocation, needed + 4095, &region) &&
        arrangeIntelRenderWorkspace(w, budget, &region, vertices, (uintptr_t)fb->memory, fb->gpu_base,
            (uint64_t)fb->stolen + fb->gpu_base, fb->memory_size) &&
        initIntelRcsQueue(&o->queue, &w->control, &w->tables, w->maps, w->map_count, 1, 0) &&
        openIntelRcsEngine(&o->engine, &o->queue, &o->regs, polls) &&
        qualifyIntelKblCache(&o->engine, hw->device->device, revision, polls) &&
        prepareIntelKblColorContext(&o->queue, &o->regs, hw->device->device,
            INTEL_RENDER_INITIAL, &w->storage[INTEL_RENDER_INITIAL], polls)) {
        /* KBL GT2, qualified against the active L3 configuration above. */
        o->limits = (struct IntelUrbLimits){32768, 128 * 1024, 64, 1856, 336, 64, o->queue.uncached_mocs};
        for (unsigned i = 0; i < INTEL_RENDER_DRAW_HEAPS; ++i) {
            unsigned map = INTEL_RENDER_FIRST_HEAP + i;
            o->heaps[i] = (struct IntelDrawHeap){map, w->storage[map]};
        }

        for (unsigned i = 0; i < INTEL_RENDER_STREAMS; ++i) {
            unsigned map = INTEL_RENDER_FIRST_STREAM + i;
            o->frames[i] = (struct IntelDrawStream){.upload = w->storage[map], .mapping = map,
                .records = o->records[i], .capacity = INTEL_RENDER_DRAWS_PER_STREAM};
        }

        struct ExecBase* SysBase = hw->exec;
        InitSemaphore(&o->lock);
        o->ready = initIntelDrawStreams(&o->streams, &o->queue, &o->regs, o->frames, INTEL_RENDER_STREAMS,
            o->heaps, INTEL_RENDER_DRAW_HEAPS) &&
            startIntelRenderService(&o->service, SysBase, o, advanceRenderer);
        if (o->ready) {
            return true;
        }
    }

    closeIntelRenderOwner(o, polls);
    return false;
}

static uint64_t recordDraw(struct IntelRenderOwner* o, struct IntelP96Target* target,
    struct IntelP96Program* program, struct IntelP96Vertices* vertices, const struct IntelVertexDraw* attributes,
    const struct IntelP96Sampler* samplers, unsigned count, const struct IntelDrawConstants* constants, bool flip_y)
{
    if (!target || !target->image || !target->image->Memory || target->image->BytesPerRow <= 0 ||
        !vertices || !attributes || !program || count > 16 || (count && !samplers) ||
        count != program->linked.texture_count) {
        return 0;
    }
    const struct RenderInfo* image = target->image;
    enum IntelRenderFormat format;
    switch (image->RGBFormat) {
        case RGBFB_R5G6B5PC: format = INTEL_RENDER_RGB565; break;
        case RGBFB_B8G8R8A8: format = INTEL_RENDER_BGRA8; break;
        case RGBFB_R8G8B8A8: format = INTEL_RENDER_RGBA8; break;
        default: return 0;
    }

    struct IntelRenderSurface color;
    struct IntelRenderWorkspace* w = &o->workspace;
    int index = bindIntelP96Drawable(&w->aperture, (uintptr_t)image->Memory, image->BytesPerRow,
        target->width, target->height, format, o->limits.mocs_index, &color);
    if (index < 0) {
        return 0;
    }

    struct IntelResourceGeneration* output = &target->generation;
    if (target->color_image) {
        const struct IntelRenderSurface* named = &target->color_image->image;
        if (target->color_image->generation.kind != INTEL_RESOURCE_COLOR_IMAGE ||
            target->color_image->mapping != (unsigned)index + INTEL_RENDER_PIXELS ||
            target->color_image->levels != 1 || named->gpu_address != color.gpu_address ||
            named->width != color.width || named->height != color.height || named->pitch != color.pitch ||
            named->format != INTEL_RENDER_RGBA8 || named->format != color.format) {
            return 0;
        }
        color = *named;
        output = &target->color_image->generation;
    }

    struct IntelDrawResources resources = {.program = &program->generation, .vertices = &vertices->generation,
        .target = output, .texture_count = count};
    struct IntelTextureBinding bindings[16];
    for (unsigned i = 0; i < count; ++i) {
        const struct IntelP96Sampler* sampler = &samplers[i];
        struct IntelP96Texture* texture = sampler->texture;
        if (!texture || (texture->mapping != INTEL_RENDER_TEXELS &&
                (texture->mapping < INTEL_RENDER_PIXELS || texture->mapping >= w->map_count))) {
            return 0;
        }
        resources.textures[i] = &texture->generation;
        bindings[i] = (struct IntelTextureBinding){texture->image, sampler->sampler, texture->mapping,
            texture->levels, texture->mapping >= INTEL_RENDER_PIXELS};
    }

    struct IntelVertexDraw draw = *attributes;
    draw.address = vertices->address;
    draw.size = vertices->bytes;
    for (unsigned i = 0; i < INTEL_RENDER_DRAW_HEAPS; ++i) {
        if (o->held[i].count) {
            continue;
        }
        if (!holdIntelDrawResources(&o->held[i], &resources)) {
            return 0;
        }
        const struct IntelOffscreenBatch buffers = {
            .batch = o->heaps[i].mapping, .upload = o->heaps[i].upload, .vertices = INTEL_RENDER_VERTICES,
            .target = INTEL_RENDER_PIXELS + index, .sync = INTEL_RENDER_SYNC,
            .textures = bindings, .texture_count = count, .constants = constants,
            .instruction_mapping = INTEL_RENDER_PROGRAMS, .instruction_offset = program->instruction_offset,
            .instruction_bytes = program->instruction_bytes
        };
        struct IntelDrawLease lease = {&o->held[i], releaseIntelDrawResources};
        uint64_t ticket = queueIntelDraw(&o->streams, lease, &buffers, &color, &draw,
            &program->linked, &o->limits, flip_y);
        if (!ticket) {
            releaseIntelDrawResources(&o->held[i]);
        }
        return ticket;
    }
    return 0;
}

uint64_t queueIntelP96Draw(struct IntelRenderOwner* o, struct IntelP96Target* target,
    struct IntelP96Program* program, struct IntelP96Vertices* vertices, const struct IntelVertexDraw* attributes,
    const struct IntelP96Sampler* samplers, unsigned count, const struct IntelDrawConstants* constants, bool flip_y)
{
    if (!o || !o->ready) {
        return 0;
    }

    struct ExecBase* SysBase = o->service.exec;
    ObtainSemaphore(&o->lock);
    uint64_t ticket = recordDraw(o, target, program, vertices, attributes, samplers, count, constants, flip_y);
    /* A full group can start before explicit flush. An unsealed group is
     * only submitted when intentionally sealed, keeping draw calls batched. */
    if (ticket) {
        notifyIntelRenderService(&o->service);
    }
    ReleaseSemaphore(&o->lock);
    return ticket;
}

uint64_t queueIntelP96Batch(struct IntelRenderOwner* o, const struct IntelP96Draw* draws, unsigned count)
{
    if (!o || !o->ready || !draws || !count || count > o->streams.heap_count) {
        return 0;
    }

    struct ExecBase* SysBase = o->service.exec;
    ObtainSemaphore(&o->lock);

    struct IntelDrawCheckpoint checkpoint;
    checkpointIntelDraws(&o->streams, &checkpoint);
    uint64_t ticket = 0;

    for (unsigned i = 0; i < count; ++i) {
        const struct IntelP96Draw* draw = &draws[i];
        ticket = recordDraw(o, draw->target, draw->program, draw->vertices, draw->attributes,
            draw->samplers, draw->sampler_count, draw->constants, draw->flip_y);
        if (!ticket) {
            rewindIntelDraws(&o->streams, &checkpoint);
            break;
        }
    }

    // Let earlier accepted work retire even when this group could not fit.
    sealIntelDraws(&o->streams);
    notifyIntelRenderService(&o->service);
    ReleaseSemaphore(&o->lock);
    return ticket;
}

bool flushIntelP96Draws(struct IntelRenderOwner* o)
{
    if (!o || !o->ready) {
        return false;
    }
    struct ExecBase* SysBase = o->service.exec;
    ObtainSemaphore(&o->lock);
    bool ok = !o->streams.lost;
    if (ok) {
        sealIntelDraws(&o->streams);
        notifyIntelRenderService(&o->service);
    }
    ReleaseSemaphore(&o->lock);
    return ok;
}

enum IntelDrawStatus queryIntelP96Draws(struct IntelRenderOwner* o, uint64_t ticket)
{
    if (!o || !o->ready) {
        return INTEL_DRAW_UNKNOWN;
    }
    struct ExecBase* SysBase = o->service.exec;
    ObtainSemaphore(&o->lock);
    enum IntelDrawStatus status = statusIntelDraw(&o->streams, ticket);
    ReleaseSemaphore(&o->lock);
    return status;
}

bool finishIntelP96Draws(struct IntelRenderOwner* o, uint64_t ticket, unsigned polls)
{
    if (!o || !o->ready || !polls) {
        return false;
    }
    if (!ticket) {
        return true;
    }
    if (!flushIntelP96Draws(o)) {
        return queryIntelP96Draws(o, ticket) == INTEL_DRAW_RETIRED;
    }
    advanceRenderer(o);
    enum IntelDrawStatus status = queryIntelP96Draws(o, ticket);
    if (!outstanding(status)) {
        return status == INTEL_DRAW_RETIRED;
    }

    struct IntelGraphics* card = o->hardware;
    struct ExecBase* SysBase = card->exec;
    struct IntelFenceWait timer = {0};
    if (!beginIntelFenceWait(card, &timer)) {
        /* A caller may exhaust its Exec signal bits. Its accepted submissions
         * stay owned until the same hardware retirement check succeeds. */
        ULONG start = intelFenceTime(card);
        do {
            advanceRenderer(o);
            status = queryIntelP96Draws(o, ticket);
        } while (outstanding(status) && intelFenceTime(card) - start < card->frequency);
        return status == INTEL_DRAW_RETIRED;
    }

    ULONG signal = 1UL << timer.port->mp_SigBit;
    struct IntelTicketWaiter waiter = {.task = FindTask(NULL), .ticket = ticket, .signal = signal};
    ObtainSemaphore(&o->lock);
    waiter.next = o->waiters;
    o->waiters = &waiter;
    uint64_t completed = o->streams.completed;
    for (;;) {
        status = statusIntelDraw(&o->streams, ticket);
        if (!outstanding(status)) {
            break;
        }

        /* The completion worker and timer both wake this caller. Recheck
         * under the owner lock so an early signal cannot lose retirement. */
        armIntelFenceWait(card, &timer, 1000000);
        ReleaseSemaphore(&o->lock);
        Wait(signal);
        BOOL expired = CheckIO(&timer.timer.tr_node) != NULL;
        stopIntelFenceTimer(card, &timer);
        ObtainSemaphore(&o->lock);
        status = statusIntelDraw(&o->streams, ticket);
        if (expired && completed == o->streams.completed) {
            break;
        }
        completed = o->streams.completed;
    }

    struct IntelTicketWaiter** link = &o->waiters;
    while (*link != &waiter) {
        link = &(*link)->next;
    }
    *link = waiter.next;
    ReleaseSemaphore(&o->lock);
    endIntelFenceWait(card, &timer);
    return status == INTEL_DRAW_RETIRED;
}
