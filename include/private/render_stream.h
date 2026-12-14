/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_batch.h"

/* Three six-dword cache controls follow the last draw before termination. */
enum { INTEL_DRAW_STREAM_TRAILER_WORDS = 3 * 6 };

struct IntelDrawLease {
    void* snapshot;
    void (*release)(void* snapshot);
};

struct IntelStreamDraw {
    unsigned state_mapping;
    struct IntelDrawLease lease;
};

/* The card owner supplies disjoint, read-only command mappings and reserved
 * draw records. All queue/lease operations are serialized by the card owner. */
struct IntelDrawStream {
    struct IntelRcsRegion upload;
    unsigned mapping;
    struct IntelStreamDraw* records;
    unsigned capacity, count, words;
    uint64_t ticket;
    bool sealed;
};

struct IntelDrawHeap {
    unsigned mapping;
    struct IntelRcsRegion upload;
};

struct IntelDrawStreams {
    struct IntelRcsQueue* queue;
    const struct IntelRcsRegisters* regs;
    struct IntelDrawStream* streams;
    unsigned capacity, first, used;
    const struct IntelDrawHeap* heaps;
    unsigned heap_count;
    uint64_t issued, completed;
    bool running, lost;
};

struct IntelDrawCheckpoint {
    uint64_t issued;
    unsigned used, count, words;
    uint32_t end;
};

bool initIntelDrawStreams(struct IntelDrawStreams* s, struct IntelRcsQueue* queue,
    const struct IntelRcsRegisters* regs, struct IntelDrawStream* streams, unsigned capacity,
    const struct IntelDrawHeap* heaps, unsigned heap_count);

/* Transfers an already-retained snapshot (board bitmap lock, immutable
 * versions of shader/texture/vertex data and the writable CPU draw slot)
 * only on success. Its slot cannot be encoded again until retirement.
 * The ticket orders accepted draws. Draws in one stream share a ticket. */
uint64_t queueIntelDraw(struct IntelDrawStreams* s, struct IntelDrawLease lease,
    const struct IntelOffscreenBatch* b, const struct IntelRenderSurface* target,
    const struct IntelVertexDraw* draw, const struct IntelLinkedColor* program,
    const struct IntelUrbLimits* limits, bool flip_y);

/* The owner must exclude GPU dispatch and completion until the batch either
 * commits or rolls back. The previous tail may already be submitted. */
void checkpointIntelDraws(const struct IntelDrawStreams* streams, struct IntelDrawCheckpoint* checkpoint);
void rewindIntelDraws(struct IntelDrawStreams* streams, const struct IntelDrawCheckpoint* checkpoint);

/* Seal starts no waiting. Service performs at most one retirement check and
 * one ELSP submission. The owner calls it on flush and completion/work events.
 * A failed submission stays queued, and a pending one keeps every lease. */
void sealIntelDraws(struct IntelDrawStreams* s);
bool serviceIntelDraws(struct IntelDrawStreams* s);

enum IntelDrawStatus {
    INTEL_DRAW_UNKNOWN, INTEL_DRAW_QUEUED, INTEL_DRAW_SUBMITTED, INTEL_DRAW_RETIRED,
    INTEL_DRAW_CANCELED, INTEL_DRAW_INDETERMINATE
};

/* Loss is terminal for this context. Never replay accepted GPU work.
 * Canceled denotes accepted CPU records that never reached ELSP. An
 * indeterminate ticket retains all allocations until a proven retirement. */
void loseIntelDrawStreams(struct IntelDrawStreams* s);
enum IntelDrawStatus statusIntelDraw(const struct IntelDrawStreams* s, uint64_t ticket);
