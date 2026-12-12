/* SPDX-License-Identifier: MPL-2.0 */
#include "programmable.h"
#include "render_memory.h"
#include "sampled_image.h"
#include "hardware.h"
#include "blitter.h"
#include "render_fill.h"

#include <boardinfo.h>
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/exec.h>

enum { POLLS = 8192, ALIGNMENT = 64 };

static const struct IntelUploadBudget upload_budget = {
    .instructions = INTEL_PROGRAM_HEAP,
    .vertices = 1024 * 1024,
    .texels = 4 * 1024 * 1024,
    .uniforms = 2 * INTEL_PROGRAM_MAX_UNIFORM_WORDS * sizeof(uint32_t)
};

struct Intel3DContext {
    struct Intel3DDevice* device;
    struct Intel3DResource* resources;
    struct Intel3DResource* solid;
    struct IntelP96Target target;
    struct RenderInfo surface;
    APTR allocation;
    uint64_t last;
    bool closing;
};

struct Intel3DResource {
    union {
        struct IntelResourceGeneration generation;
        struct IntelP96Program program;
        struct IntelP96Vertices vertices;
        struct IntelP96Texture texture;
    };
    struct Intel3DResource* next;
    struct Intel3DResource* arena_next;
    struct Intel3DContext* context;
    uint32_t bytes, offset, span;
    uint8_t slots;
    bool live;
    uint8_t binary[];
};

static uint32_t alignedSize(uint32_t bytes)
{
    return (bytes + ALIGNMENT - 1) & ~(ALIGNMENT - 1U);
}

static unsigned colorBytes(ULONG format)
{
    switch (format) {
        case RGBFB_R5G6B5PC: return 2;
        case RGBFB_B8G8R8A8:
        case RGBFB_R8G8B8A8: return 4;
        default: return 0;
    }
}

static struct Intel3DResource** arena(struct Intel3DDevice* device, enum IntelResourceKind kind)
{
    return kind == INTEL_RESOURCE_VERTICES ? &device->vertices : &device->images;
}

static void destroyResource(struct IntelResourceGeneration* generation)
{
    struct Intel3DResource* resource = (struct Intel3DResource*)generation;
    struct Intel3DContext* context = resource->context;
    struct Intel3DResource** link = &context->resources;
    while (*link != resource) {
        link = &(*link)->next;
    }
    *link = resource->next;

    if (resource->span) {
        link = arena(context->device, generation->kind);
        while (*link != resource) {
            link = &(*link)->arena_next;
        }
        *link = resource->arena_next;
    }

    struct ExecBase* SysBase = context->device->hardware->exec;
    FreeMem(resource, resource->bytes);
}

static struct Intel3DResource* newResource(struct Intel3DContext* context, enum IntelResourceKind kind,
    uint32_t binary_bytes)
{
    struct ExecBase* SysBase = context->device->hardware->exec;
    uint32_t size = sizeof(struct Intel3DResource) + binary_bytes;
    struct Intel3DResource* resource = AllocMem(size, MEMF_PUBLIC | MEMF_CLEAR);
    if (!resource) {
        return NULL;
    }

    resource->generation = (struct IntelResourceGeneration){kind, 1, destroyResource};
    resource->context = context;
    resource->bytes = size;
    resource->live = true;
    resource->next = context->resources;
    context->resources = resource;
    return resource;
}

static bool reserveUpload(struct Intel3DResource* resource, unsigned mapping, uint32_t bytes)
{
    struct Intel3DDevice* device = resource->context->device;
    struct Intel3DResource** link = arena(device, resource->generation.kind);
    uint32_t capacity = device->renderer.workspace.storage[mapping].bytes;
    uint32_t offset = 0;
    if (!bytes || bytes > capacity) {
        return false;
    }

    uint32_t span = alignedSize(bytes);
    while (*link && span > (*link)->offset - offset) {
        offset = (*link)->offset + (*link)->span;
        link = &(*link)->arena_next;
    }
    if (span > capacity - offset) {
        return false;
    }

    resource->offset = offset;
    resource->span = span;
    resource->arena_next = *link;
    *link = resource;
    return true;
}

/* Once an allocation has no queued draws it is legal to return it to P96.
 * The client's target reference is released by close, never by the worker. */
static void destroyTarget(struct IntelResourceGeneration* generation)
{
    struct IntelP96Target* target = (struct IntelP96Target*)generation;
    struct Intel3DContext* context = (void*)((char*)target - offsetof(struct Intel3DContext, target));
    struct BoardInfo* board = context->device->board;
    board->FreeCardMem(board, context->allocation);
}

struct Intel3DContext* openIntel3D(struct Intel3DDevice* device, ULONG format, UWORD width, UWORD height)
{
    unsigned cpp = colorBytes(format);
    if (!device || !cpp || !width || !height || width > 4096 || height > 4096) {
        return NULL;
    }

    struct ExecBase* SysBase = device->hardware->exec;
    struct BoardInfo* board = device->board;
    uint32_t pitch = alignedSize((uint32_t)width * cpp);
    struct Intel3DContext* context = AllocMem(sizeof(*context), MEMF_PUBLIC | MEMF_CLEAR);
    if (!context) {
        return NULL;
    }

    context->allocation = board->AllocCardMem(board, pitch * height + ALIGNMENT - 1,
        FALSE, FALSE, 0, NULL, RGBFB_NONE);
    if (!context->allocation) {
        FreeMem(context, sizeof(*context));
        return NULL;
    }

    /* The board lock serializes setup and forcewake changes with Picasso96's
     * independent copy engine. Leave the existing BCS context active. */
    if (!device->contexts) {
        if ((device->renderer.board && !closeIntelRenderOwner(&device->renderer, POLLS)) ||
            !openIntelRenderOwner(&device->renderer, device->hardware, device->scanout, board, &upload_budget, POLLS)) {
            board->FreeCardMem(board, context->allocation);
            FreeMem(context, sizeof(*context));
            return NULL;
        }
    }

    uintptr_t memory = ((uintptr_t)context->allocation + ALIGNMENT - 1) & ~(uintptr_t)(ALIGNMENT - 1);
    context->device = device;
    context->surface = (struct RenderInfo){.Memory = (APTR)memory, .BytesPerRow = pitch, .RGBFormat = format};
    context->target = (struct IntelP96Target){{INTEL_RESOURCE_TARGET, 1, destroyTarget},
        &context->surface, width, height};
    ++device->contexts;
    return context;
}

static struct Intel3DProgram* createProgram(struct Intel3DContext* context, const void* binary, ULONG bytes)
{
    struct IntelLinkedColor checked;
    if (!context || context->closing ||
        !readIntelProgram(binary, bytes, &checked) || !checked.reflected) {
        return NULL;
    }

    struct Intel3DDevice* device = context->device;
    struct ExecBase* SysBase = device->hardware->exec;
    ObtainSemaphore(&device->renderer.lock);
    struct Intel3DResource* resource = newResource(context, INTEL_RESOURCE_PROGRAM, bytes);
    if (resource) {
        CopyMem((APTR)binary, resource->binary, bytes);
        if (!readIntelProgram(resource->binary, bytes, &resource->program.linked) ||
            !resource->program.linked.reflected) {
            dropIntelGeneration(&resource->generation);
            resource = NULL;
        }
    }
    ReleaseSemaphore(&device->renderer.lock);
    return (void*)resource;
}

static void deleteResource(struct Intel3DContext* context, struct Intel3DResource* resource,
    enum IntelResourceKind kind)
{
    if (!context || context->closing || !resource) {
        return;
    }

    struct Intel3DDevice* device = context->device;
    struct ExecBase* SysBase = device->hardware->exec;
    ObtainSemaphore(&device->renderer.lock);
    if (resource->context == context && resource->live && resource->generation.kind == kind) {
        resource->live = false;
        dropIntelGeneration(&resource->generation);
    }
    ReleaseSemaphore(&device->renderer.lock);
}

static void deleteProgram(struct Intel3DContext* context, struct Intel3DProgram* program)
{
    deleteResource(context, (void*)program, INTEL_RESOURCE_PROGRAM);
}

typedef uint32_t VertexWord __attribute__((may_alias));

static struct Intel3DResource* uploadVertexWords(struct Intel3DContext* context,
    const VertexWord* words, uint32_t bytes, UWORD slots)
{
    struct Intel3DDevice* device = context->device;
    const struct IntelRcsRegion* upload = &device->renderer.workspace.storage[INTEL_RENDER_VERTICES];
    struct ExecBase* SysBase = device->hardware->exec;
    ObtainSemaphore(&device->renderer.lock);
    struct Intel3DResource* resource = newResource(context, INTEL_RESOURCE_VERTICES, 0);
    if (resource && !reserveUpload(resource, INTEL_RENDER_VERTICES, bytes)) {
        dropIntelGeneration(&resource->generation);
        resource = NULL;
    }
    if (resource) {
        volatile uint32_t* output = upload->cpu + resource->offset / 4;
        for (uint32_t i = 0; i < bytes / 4; ++i) {
            output[i] = intelGpuWord(words[i]);
        }

        resource->vertices.address = device->renderer.workspace.maps[INTEL_RENDER_VERTICES].address + resource->offset;
        resource->vertices.bytes = bytes;
        resource->slots = slots;
    }
    ReleaseSemaphore(&device->renderer.lock);
    return resource;
}

static struct Intel3DVertices* uploadVertices(struct Intel3DContext* context,
    const FLOAT* attributes, ULONG count, UWORD slots)
{
    if (!context || context->closing || !attributes || ((uintptr_t)attributes & 1) ||
        !count || !slots || slots > INTEL_PROGRAM_MAX_ATTRIBUTES) {
        return NULL;
    }

    const struct IntelRcsRegion* upload = &context->device->renderer.workspace.storage[INTEL_RENDER_VERTICES];
    if (count > upload->bytes / (16 * slots)) {
        return NULL;
    }

    return (void*)uploadVertexWords(context, (const VertexWord*)attributes, count * 16 * slots, slots);
}

static void deleteVertices(struct Intel3DContext* context, struct Intel3DVertices* vertices)
{
    deleteResource(context, (void*)vertices, INTEL_RESOURCE_VERTICES);
}

static struct Intel3DImage* uploadImage(struct Intel3DContext* context,
    const UBYTE* rgba, UWORD width, UWORD height, ULONG source_pitch)
{
    if (!context || context->closing || !rgba || !width || !height || width > 16384 || height > 16384 ||
        source_pitch < 4U * width || source_pitch > UINT32_MAX / height) {
        return NULL;
    }

    struct Intel3DDevice* device = context->device;
    const struct IntelRcsRegion* upload = &device->renderer.workspace.storage[INTEL_RENDER_TEXELS];
    uint32_t pitch = alignedSize((uint32_t)width * 4);
    uint32_t rows = (height + 3U) & ~3U;
    if (rows > (upload->bytes - ALIGNMENT) / pitch) {
        return NULL;
    }

    struct ExecBase* SysBase = device->hardware->exec;
    ObtainSemaphore(&device->renderer.lock);
    uint32_t bytes = pitch * rows + ALIGNMENT;
    struct Intel3DResource* resource = newResource(context, INTEL_RESOURCE_TEXTURE, 0);
    if (resource && !reserveUpload(resource, INTEL_RENDER_TEXELS, bytes)) {
        dropIntelGeneration(&resource->generation);
        resource = NULL;
    }
    if (resource) {
        const struct IntelRcsMapping* map = &device->renderer.workspace.maps[INTEL_RENDER_TEXELS];
        resource->texture.mapping = INTEL_RENDER_TEXELS;
        resource->texture.image = (struct IntelRenderSurface){map->address + resource->offset,
            bytes, width, height, pitch, INTEL_RENDER_RGBA8, device->renderer.limits.mocs_index};
        uint8_t descriptor[64];
        if (!encodeIntelSampledImage(&resource->texture.image, descriptor)) {
            dropIntelGeneration(&resource->generation);
            resource = NULL;
        }
    }
    if (resource) {
        volatile uint32_t* output = upload->cpu + resource->offset / 4;
        for (unsigned y = 0; y < height; ++y) {
            CopyMem((APTR)rgba, (APTR)output, 4U * width);
            for (unsigned x = width; x < pitch / 4; ++x) {
                output[x] = 0;
            }
            if (y + 1U < height) {
                rgba += source_pitch;
            }
            output += pitch / 4;
        }
        uint32_t padding = (rows - height) * pitch + ALIGNMENT;
        for (uint32_t i = 0; i < padding / 4; ++i) {
            output[i] = 0;
        }
    }
    ReleaseSemaphore(&device->renderer.lock);
    return (void*)resource;
}

static void deleteImage(struct Intel3DContext* context, struct Intel3DImage* image)
{
    deleteResource(context, (void*)image, INTEL_RESOURCE_TEXTURE);
}

static bool ownsResource(const struct Intel3DContext* context, const struct Intel3DResource* resource,
    enum IntelResourceKind kind)
{
    return resource && resource->context == context && resource->generation.kind == kind && resource->live;
}

static uint64_t queueDraw(struct Intel3DContext* context, const struct Intel3DDraw* draw)
{
    if (!context || context->closing || !draw || draw->sampler_count > INTEL_PROGRAM_MAX_SAMPLERS ||
        (draw->sampler_count && !draw->samplers)) {
        return 0;
    }

    struct Intel3DResource* program = (void*)draw->program;
    struct Intel3DResource* vertices = (void*)draw->vertices;
    if (!ownsResource(context, program, INTEL_RESOURCE_PROGRAM) ||
        !ownsResource(context, vertices, INTEL_RESOURCE_VERTICES) ||
        vertices->slots != program->program.linked.vertex_element_count) {
        return 0;
    }

    struct IntelVertexElement elements[INTEL_PROGRAM_MAX_ATTRIBUTES];
    for (unsigned i = 0; i < vertices->slots; ++i) {
        elements[i] = (struct IntelVertexElement){16 * i, INTEL_VERTEX_FLOAT4};
    }

    struct IntelP96Sampler samplers[INTEL_PROGRAM_MAX_SAMPLERS];
    for (unsigned i = 0; i < draw->sampler_count; ++i) {
        const struct Intel3DSampler* sampler = &draw->samplers[i];
        struct Intel3DResource* image = (void*)sampler->image;
        if (!ownsResource(context, image, INTEL_RESOURCE_TEXTURE) ||
            sampler->wrap_s > INTEL_3D_CLAMP || sampler->wrap_t > INTEL_3D_CLAMP) {
            return 0;
        }

        samplers[i] = (struct IntelP96Sampler){&image->texture,
            {(enum IntelTextureAddress)sampler->wrap_s, (enum IntelTextureAddress)sampler->wrap_t,
                sampler->linear_min, sampler->linear_mag}};
    }

    struct IntelRenderOwner* owner = &context->device->renderer;
    const struct IntelVertexDraw attributes = {.first = draw->first, .count = draw->count,
        .stride = 16 * vertices->slots, .mocs_index = owner->limits.mocs_index,
        .primitive = INTEL_DRAW_TRIANGLES, .elements = elements, .element_count = vertices->slots,
        .x0 = draw->x0, .x1 = draw->x1, .y0 = draw->y0, .y1 = draw->y1};
    const struct IntelDrawConstants constants = {
        {draw->uniforms[0], draw->uniforms[1]}, {draw->uniform_words[0], draw->uniform_words[1]}};
    uint64_t ticket = queueIntelP96Draw(owner, &context->target, &program->program, &vertices->vertices,
        &attributes, samplers, draw->sampler_count, &constants, draw->flip_y);
    if (ticket) {
        context->last = ticket;
    }
    return ticket;
}

static BOOL flush(struct Intel3DContext* context)
{
    return context && !context->closing && flushIntelP96Draws(&context->device->renderer);
}

static enum Intel3DStatus status(struct Intel3DContext* context, uint64_t ticket)
{
    _Static_assert((int)INTEL_DRAW_RETIRED == INTEL_3D_RETIRED &&
        (int)INTEL_DRAW_INDETERMINATE == INTEL_3D_INDETERMINATE, "Intel ticket status order");
    return context ? (enum Intel3DStatus)queryIntelP96Draws(&context->device->renderer, ticket) : INTEL_3D_UNKNOWN;
}

static BOOL finish(struct Intel3DContext* context)
{
    if (!context || !finishIntelP96Draws(&context->device->renderer, context->last, POLLS)) {
        return FALSE;
    }

    context->last = 0;
    return TRUE;
}

static BOOL target(struct Intel3DContext* context, struct RenderInfo* surface)
{
    if (!context || !surface || context->closing || context->last) {
        return FALSE;
    }

    *surface = context->surface;
    return TRUE;
}

static BOOL present(struct Intel3DContext* context, const struct RenderInfo* destination,
    WORD sx, WORD sy, WORD dx, WORD dy, WORD width, WORD height)
{
    if (!context || context->closing || !destination ||
        destination->RGBFormat != context->surface.RGBFormat || sx < 0 || sy < 0 || dx < 0 || dy < 0 ||
        width <= 0 || height <= 0 || (unsigned)sx + width > context->target.width ||
        (unsigned)sy + height > context->target.height ||
        !finish(context)) {
        return FALSE;
    }

    return copyIntelBltRect(context->device->board, &context->surface, destination,
        sx, sy, dx, dy, width, height, context->surface.RGBFormat) == INTEL_BLT_COPY_RETIRED;
}

static struct Intel3DResource* uploadClearTriangle(struct Intel3DContext* context, ULONG rgba)
{
    uint32_t color = __builtin_bswap32(rgba);
    const VertexWord triangle[] = {
        0xbf800000, 0xbf800000, 0, 0x3f800000, color,
        0x40400000, 0xbf800000, 0, 0x3f800000, color,
        0xbf800000, 0x40400000, 0, 0x3f800000, color
    };
    return uploadVertexWords(context, triangle, sizeof(triangle), 0);
}

static uint64_t queueColorClears(struct Intel3DContext* context, const struct Intel3DClearRect* clears,
    unsigned count, bool submit)
{
    enum { CAPACITY = sizeof(((struct IntelRenderOwner*)0)->held) / sizeof(struct IntelHeldResources) };
    if (!context || context->closing || !clears || !count || count > CAPACITY) {
        return 0;
    }

    for (unsigned i = 0; i < count; ++i) {
        const struct Intel3DClearRect* clear = &clears[i];
        if (!clear->width || !clear->height || (unsigned)clear->x + clear->width > context->target.width ||
            (unsigned)clear->y + clear->height > context->target.height) {
            return 0;
        }
    }

    struct IntelRenderOwner* owner = &context->device->renderer;
    if (!context->solid) {
        struct ExecBase* SysBase = context->device->hardware->exec;
        ObtainSemaphore(&owner->lock);
        context->solid = newResource(context, INTEL_RESOURCE_PROGRAM, 0);
        if (context->solid) {
            context->solid->program.linked = *intelRcsColorProgram();
        }
        ReleaseSemaphore(&owner->lock);
        if (!context->solid) {
            return 0;
        }
    }

    struct Intel3DResource* vertices[CAPACITY];
    struct IntelVertexDraw attributes[CAPACITY];
    struct IntelP96Draw draws[CAPACITY];
    static const struct IntelVertexElement elements[] = {{0, INTEL_VERTEX_FLOAT4}, {16, INTEL_VERTEX_RGBA8_UNORM}};
    unsigned prepared = 0;
    for (; prepared < count; ++prepared) {
        const struct Intel3DClearRect* clear = &clears[prepared];
        vertices[prepared] = uploadClearTriangle(context, clear->rgba);
        if (!vertices[prepared]) {
            break;
        }

        attributes[prepared] = (struct IntelVertexDraw){
            .count = 3, .stride = 5 * sizeof(VertexWord), .mocs_index = owner->limits.mocs_index,
            .primitive = INTEL_DRAW_TRIANGLES, .elements = elements, .element_count = 2,
            .x0 = clear->x, .y0 = clear->y, .x1 = clear->x + clear->width, .y1 = clear->y + clear->height
        };
        draws[prepared] = (struct IntelP96Draw){
            .target = &context->target, .program = &context->solid->program,
            .vertices = &vertices[prepared]->vertices, .attributes = &attributes[prepared]
        };
    }

    uint64_t ticket = 0;
    if (prepared == count) {
        if (submit) {
            ticket = queueIntelP96Batch(owner, draws, count);
        } else {
            ticket = queueIntelP96Draw(owner, &context->target, &context->solid->program,
                &vertices[0]->vertices, &attributes[0], NULL, 0, NULL, false);
        }
    }
    while (prepared) {
        deleteVertices(context, (void*)vertices[--prepared]);
    }
    if (ticket) {
        context->last = ticket;
    }
    return ticket;
}

static uint64_t clearColor(struct Intel3DContext* context, UWORD x, UWORD y, UWORD width, UWORD height, ULONG rgba)
{
    const struct Intel3DClearRect clear = {x, y, width, height, rgba};
    return queueColorClears(context, &clear, 1, false);
}

uint64_t queueIntel3DClears(struct Intel3DContext* context, const struct Intel3DClearRect* clears, unsigned count)
{
    return queueColorClears(context, clears, count, true);
}

static BOOL closeContext(struct Intel3DContext* context)
{
    if (!context) {
        return FALSE;
    }

    struct Intel3DDevice* device = context->device;
    struct BoardInfo* board = device->board;
    struct ExecBase* SysBase = device->hardware->exec;
    context->closing = true;
    if (context->last && !finish(context)) {
        if (status(context, context->last) != INTEL_3D_CANCELED) {
            return FALSE;
        }
        context->last = 0;
    }

    ObtainSemaphore(&board->BoardLock);
    bool last = device->contexts == 1;
    if (last && !closeIntelRenderOwner(&device->renderer, POLLS)) {
        ReleaseSemaphore(&board->BoardLock);
        return FALSE;
    }

    if (!last) {
        ObtainSemaphore(&device->renderer.lock);
    }
    while (context->resources) {
        dropIntelGeneration(&context->resources->generation);
    }
    if (!last) {
        ReleaseSemaphore(&device->renderer.lock);
    }
    dropIntelGeneration(&context->target.generation);
    --device->contexts;
    ReleaseSemaphore(&board->BoardLock);
    FreeMem(context, sizeof(*context));
    return TRUE;
}

const struct Intel3DInterface intel3DInterface = {
    .version = INTEL_3D_INTERFACE_VERSION,
    .size = sizeof(intel3DInterface),
    .open = openIntel3DOnBoard,
    .close = closeContext,
    .createProgram = createProgram,
    .deleteProgram = deleteProgram,
    .uploadVertices = uploadVertices,
    .deleteVertices = deleteVertices,
    .uploadImage = uploadImage,
    .deleteImage = deleteImage,
    .queue = queueDraw,
    .flush = flush,
    .status = status,
    .finish = finish,
    .target = target,
    .present = present,
    .clearColor = clearColor
};
