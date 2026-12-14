/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_stream.h"
#include "render_resources.h"
#include "render_service.h"
#include <exec/semaphores.h>
#include "render_workspace.h"

struct BoardInfo;
struct RenderInfo;
struct IntelGraphics;
struct IntelScanout;

/* One owner per physical P96 board, serialized by BoardLock. It may service
 * successive GL contexts. Each draw binds all its own resources and state. */
struct IntelRenderOwner {
    struct BoardInfo* board;
    void* allocation;
    struct IntelRenderWorkspace workspace;
    struct IntelRcsRegisters regs;
    struct IntelRcsQueue queue;
    struct IntelRcsEngine engine;
    struct IntelUrbLimits limits;
    struct IntelDrawStreams streams;
    struct IntelDrawStream frames[INTEL_RENDER_STREAMS];
    struct IntelStreamDraw records[INTEL_RENDER_STREAMS][INTEL_RENDER_DRAWS_PER_STREAM];
    struct IntelDrawHeap heaps[INTEL_RENDER_DRAW_HEAPS];
    struct IntelHeldResources held[INTEL_RENDER_DRAW_HEAPS];
    struct IntelRenderService service;
    struct SignalSemaphore lock;
    struct IntelGraphics* hardware;
    struct IntelTicketWaiter* waiters;
    bool ready;
};

bool openIntelRenderOwner(struct IntelRenderOwner* owner, struct IntelGraphics* hardware,
    const struct IntelScanout* fb, struct BoardInfo* board, const struct IntelUploadBudget* budget,
    const struct IntelRcsRegion* vertices, unsigned polls);
bool closeIntelRenderOwner(struct IntelRenderOwner* owner, unsigned polls);

/* Typed card-owned resources; the accepted snapshot outlives client deletion.
 * The target destructor must release task-affine bitmap locks on their owner.
 * The draw is constructed from one set of typed generations, so the recorded
 * native program, vertex bytes and sampler bindings have those same owners. */
struct IntelP96Program {
    struct IntelResourceGeneration generation;
    struct IntelLinkedColor linked;
    uint32_t instruction_offset, instruction_bytes;
};

struct IntelP96Vertices {
    struct IntelResourceGeneration generation;
    uint64_t address;
    uint32_t bytes;
};

struct IntelP96Target {
    struct IntelResourceGeneration generation;
    const struct RenderInfo* image;
    unsigned width, height;
    struct IntelP96Texture* color_image;
};

struct IntelP96Texture {
    struct IntelResourceGeneration generation;
    struct IntelRenderSurface image;
    unsigned mapping, levels;
};

struct IntelP96Sampler {
    struct IntelP96Texture* texture;
    struct IntelSampleState sampler;
};

struct IntelP96Draw {
    struct IntelP96Target* target;
    struct IntelP96Program* program;
    struct IntelP96Vertices* vertices;
    const struct IntelVertexDraw* attributes;
    const struct IntelP96Sampler* samplers;
    unsigned sampler_count;
    const struct IntelDrawConstants* constants;
    bool flip_y;
};

uint64_t queueIntelP96Draw(struct IntelRenderOwner* owner, struct IntelP96Target* target,
    struct IntelP96Program* program, struct IntelP96Vertices* vertices, const struct IntelVertexDraw* attributes,
    const struct IntelP96Sampler* samplers, unsigned sampler_count, const struct IntelDrawConstants* constants, bool flip_y);

/* Copy a group of ordered draw inputs before making any of it visible to
 * the worker. A zero ticket means no draw from this group was accepted. */
uint64_t queueIntelP96Batch(struct IntelRenderOwner* owner, const struct IntelP96Draw* draws, unsigned count);

/* Must be serviced by the serialized card owner on GPU completion while a
 * submitted queue is active. The synchronous boundary is explicit. */
bool flushIntelP96Draws(struct IntelRenderOwner* owner);
bool finishIntelP96Draws(struct IntelRenderOwner* owner, uint64_t ticket, unsigned polls);

enum IntelDrawStatus queryIntelP96Draws(struct IntelRenderOwner* owner, uint64_t ticket);
