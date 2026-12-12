/* SPDX-License-Identifier: MPL-2.0 */
#include "render_stream.h"
#include "render_memory.h"

bool initIntelDrawStreams(struct IntelDrawStreams* s, struct IntelRcsQueue* q,
    const struct IntelRcsRegisters* regs, struct IntelDrawStream* streams, unsigned capacity,
    const struct IntelDrawHeap* heaps, unsigned heap_count)
{
    if (!s || s->queue || !q || q->blitter || !q->enabled || !q->pinned || q->pending ||
        q->initial_state != INTEL_CONTEXT_SAVED || !q->mappings || !regs || !regs->read ||
        !regs->write || !streams || !capacity || !heaps || !heap_count) {
        return false;
    }

    for (unsigned i = 0; i < capacity; ++i) {
        const struct IntelDrawStream* stream = &streams[i];
        if (!stream->records || !stream->capacity || stream->count || stream->words || stream->sealed ||
            stream->ticket || stream->mapping >= q->mapping_count || stream->mapping == q->state_mapping ||
            !stream->upload.cpu || ((uintptr_t)stream->upload.cpu & 3) || (stream->upload.ggtt & 4095)) {
            return false;
        }
        const struct IntelRcsMapping* map = &q->mappings[stream->mapping];
        if (map->writable || stream->upload.bytes != map->bytes || stream->upload.physical != map->physical) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (stream->mapping == streams[j].mapping) {
                return false;
            }
        }
    }

    for (unsigned i = 0; i < heap_count; ++i) {
        const struct IntelDrawHeap* h = &heaps[i];
        if (h->mapping >= q->mapping_count || h->mapping == q->state_mapping ||
            !h->upload.cpu || ((uintptr_t)h->upload.cpu & 3) || (h->upload.ggtt & 4095)) {
            return false;
        }
        const struct IntelRcsMapping* map = &q->mappings[h->mapping];
        if (map->writable || h->upload.physical != map->physical || h->upload.bytes != map->bytes) {
            return false;
        }
        for (unsigned j = 0; j < capacity; ++j) {
            if (h->mapping == streams[j].mapping) {
                return false;
            }
        }
        for (unsigned j = 0; j < i; ++j) {
            if (h->mapping == heaps[j].mapping) {
                return false;
            }
        }
    }

    *s = (struct IntelDrawStreams){.queue = q, .regs = regs, .streams = streams,
        .capacity = capacity, .heaps = heaps, .heap_count = heap_count};
    return true;
}

static struct IntelDrawStream* streamAt(const struct IntelDrawStreams* s, unsigned index)
{
    unsigned until_wrap = s->capacity - s->first;
    return &s->streams[index < until_wrap ? s->first + index : index - until_wrap];
}

uint64_t queueIntelDraw(struct IntelDrawStreams* s, struct IntelDrawLease lease,
    const struct IntelOffscreenBatch* b, const struct IntelRenderSurface* target,
    const struct IntelVertexDraw* draw, const struct IntelLinkedColor* program,
    const struct IntelUrbLimits* limits, bool flip_y)
{
    if (!s || !s->queue || s->lost || !lease.snapshot || !lease.release || !b ||
        (b->texture_count && !b->textures) || b->texture_count > 16) {
        return 0;
    }

    /* A stream is command-only. Draw-local shader/state storage must also be
     * exclusive until completion; future texture or vertex inputs can share
     * immutable data generations held by the snapshot. */
    for (unsigned i = 0; i < s->capacity; ++i) {
        const struct IntelDrawStream* stream = &s->streams[i];
        if (b->batch == stream->mapping || b->vertices == stream->mapping) {
            return 0;
        }
        for (unsigned j = 0; j < b->texture_count; ++j) {
            if (b->textures[j].mapping == stream->mapping) {
                return 0;
            }
        }
        for (unsigned j = 0; j < stream->count; ++j) {
            if (b->batch == stream->records[j].state_mapping) {
                return 0;
            }
        }
    }

    bool owns_heap = false;
    for (unsigned i = 0; i < s->heap_count; ++i) {
        const struct IntelDrawHeap* h = &s->heaps[i];
        if (b->batch == h->mapping) {
            owns_heap = h->upload.cpu == b->upload.cpu && h->upload.ggtt == b->upload.ggtt &&
                h->upload.physical == b->upload.physical && h->upload.bytes == b->upload.bytes;
        }
        if (b->vertices == h->mapping) {
            return 0;
        }
        for (unsigned j = 0; j < b->texture_count; ++j) {
            if (b->textures[j].mapping == h->mapping) {
                return 0;
            }
        }
    }
    if (!owns_heap) {
        return 0;
    }

    struct IntelDrawStream* stream = s->used ? streamAt(s, s->used - 1) : NULL;
    bool new_stream = !stream || stream->sealed;
    if (new_stream) {
        if (s->used == s->capacity || s->issued == UINT64_MAX) {
            return 0;
        }
        stream = streamAt(s, s->used);
    }

    size_t words = encodeIntelOffscreenDraw(s->queue, b, target, draw, program, limits, flip_y);
    if (!words) {
        return 0;
    }
    unsigned offset = stream->words ? stream->words - 1 : 0;
    if (words > stream->upload.bytes / 4 - offset) {
        /* Let the existing group progress, caller still owns this draw. */
        stream->sealed = stream->count != 0;
        return 0;
    }

    for (size_t i = 0; i < words; ++i) {
        stream->upload.cpu[offset + i] = b->upload.cpu[i];
    }
    if (new_stream) {
        ++s->used;
        stream->ticket = ++s->issued;
    }
    stream->words = offset + words;
    stream->records[stream->count++] = (struct IntelStreamDraw){b->batch, lease};
    stream->sealed = stream->count == stream->capacity;
    return stream->ticket;
}

void sealIntelDraws(struct IntelDrawStreams* s)
{
    if (s && s->used) {
        streamAt(s, s->used - 1)->sealed = true;
    }
}

static void releaseStream(struct IntelDrawStream* stream)
{
    for (unsigned i = 0; i < stream->count; ++i) {
        struct IntelDrawLease* lease = &stream->records[i].lease;
        lease->release(lease->snapshot);
    }
    stream->words = stream->count = 0;
    stream->sealed = false;
    stream->ticket = 0;
}

void checkpointIntelDraws(const struct IntelDrawStreams* s, struct IntelDrawCheckpoint* checkpoint)
{
    *checkpoint = (struct IntelDrawCheckpoint){.issued = s->issued, .used = s->used};
    if (s->used) {
        const struct IntelDrawStream* tail = streamAt(s, s->used - 1);
        if (!tail->sealed) {
            checkpoint->count = tail->count;
            checkpoint->words = tail->words;
            checkpoint->end = tail->upload.cpu[tail->words - 1];
        }
    }
}

void rewindIntelDraws(struct IntelDrawStreams* s, const struct IntelDrawCheckpoint* checkpoint)
{
    for (unsigned i = checkpoint->used; i < s->used; ++i) {
        releaseStream(streamAt(s, i));
    }

    if (checkpoint->count) {
        struct IntelDrawStream* tail = streamAt(s, checkpoint->used - 1);
        for (unsigned i = checkpoint->count; i < tail->count; ++i) {
            struct IntelDrawLease* lease = &tail->records[i].lease;
            lease->release(lease->snapshot);
        }

        if (tail->count != checkpoint->count) {
            tail->upload.cpu[checkpoint->words - 1] = checkpoint->end;
            tail->count = checkpoint->count;
            tail->words = checkpoint->words;
        }
        tail->sealed = false;
    }

    s->used = checkpoint->used;
    s->issued = checkpoint->issued;
}

void loseIntelDrawStreams(struct IntelDrawStreams* s)
{
    if (!s || !s->queue || s->lost) {
        return;
    }
    s->lost = true;
    unsigned submitted = s->running ? 1 : 0;
    for (unsigned i = submitted; i < s->used; ++i) {
        releaseStream(streamAt(s, i));
    }
    s->used = submitted;
}

enum IntelDrawStatus statusIntelDraw(const struct IntelDrawStreams* s, uint64_t ticket)
{
    if (!s || !ticket || ticket > s->issued) {
        return INTEL_DRAW_UNKNOWN;
    }
    if (ticket <= s->completed) {
        return INTEL_DRAW_RETIRED;
    }
    if (s->running && streamAt(s, 0)->ticket == ticket) {
        return s->lost ? INTEL_DRAW_INDETERMINATE : INTEL_DRAW_SUBMITTED;
    }
    return s->lost ? INTEL_DRAW_CANCELED : INTEL_DRAW_QUEUED;
}

bool serviceIntelDraws(struct IntelDrawStreams* s)
{
    if (!s || !s->queue) {
        return false;
    }
    if (s->running) {
        if (!pollIntelRcsQueue(s->queue, s->regs, 1)) {
            return true;
        }

        struct IntelDrawStream* stream = streamAt(s, 0);
        s->completed = stream->ticket;
        releaseStream(stream);
        s->running = false;
        --s->used;
        if (++s->first == s->capacity) {
            s->first = 0;
        }
    }

    if (s->used) {
        struct IntelDrawStream* stream = streamAt(s, 0);
        if (stream->sealed) {
            s->running = submitIntelRcsQueue(s->queue, s->regs, stream->mapping, &stream->upload, 0, stream->words * 4);
            return s->running;
        }
    }
    return true;
}
