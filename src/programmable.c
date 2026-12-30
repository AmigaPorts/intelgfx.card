/* SPDX-License-Identifier: MPL-2.0 */
#include "programmable.h"
#include "depth_attachment.h"
#include "render_memory.h"
#include "sampled_image.h"
#include "mip_layout.h"
#include "hardware.h"
#include "blitter.h"
#include "render_fill.h"

#include <boardinfo.h>
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/pcie.h>

enum { POLLS = 8192, ALIGNMENT = 64 };

static const struct IntelUploadBudget upload_budget = {
    .instructions = INTEL_PROGRAM_HEAP,
    .vertices = 1024 * 1024,
    .texels = 4 * 1024 * 1024,
    .programs = 1024 * 1024,
    .uniforms = 2 * INTEL_PROGRAM_MAX_UNIFORM_WORDS * sizeof(uint32_t)
};

struct Intel3DContext {
    struct Intel3DDevice* device;
    struct Intel3DResource* resources;
    struct Intel3DResource* retired_card_images;
    struct Intel3DResource* solid;
    struct IntelP96Target target;
    struct RenderInfo surface;
    APTR allocation;
    APTR depth_allocation;
    struct IntelDepthAttachment attachments;
    uint64_t last;
    bool closing;
    bool owns_card_images;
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
    APTR card_allocation;
    uint32_t bytes, offset, span, index_count, maximum_index, dma_bytes;
    uint8_t slots, index_width;
    bool live;
    _Alignas(4) uint8_t binary[];
};

struct IntelColorStorage {
    struct RenderInfo surface;
    struct IntelP96Target target;
};

/* The retirement worker only transfers ownership. The client releases P96
 * allocations outside the engine semaphore, under the usual board lock. */
static void freeCardImages(struct Intel3DContext* context, struct Intel3DResource* retired)
{
    struct Intel3DDevice* device = context->device;
    struct ExecBase* SysBase = device->hardware->exec;
    while (retired) {
        struct Intel3DResource* next = retired->next;
        device->board->FreeCardMem(device->board, retired->card_allocation);
        FreeMem(retired, retired->bytes);
        retired = next;
    }
}

static void reapCardImages(struct Intel3DContext* context)
{
    struct Intel3DDevice* device = context->device;
    struct ExecBase* SysBase = device->hardware->exec;
    ObtainSemaphore(&device->renderer.lock);
    struct Intel3DResource* retired = context->retired_card_images;
    context->retired_card_images = NULL;
    ReleaseSemaphore(&device->renderer.lock);
    if (retired) {
        ObtainSemaphore(&device->board->BoardLock);
        freeCardImages(context, retired);
        ReleaseSemaphore(&device->board->BoardLock);
    }
}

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
    switch (kind) {
        case INTEL_RESOURCE_VERTICES: return &device->vertices;
        case INTEL_RESOURCE_PROGRAM: return &device->programs;
        default: return &device->images;
    }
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
    if (resource->card_allocation) {
        resource->next = context->retired_card_images;
        context->retired_card_images = resource;
        return;
    }

    struct ExecBase* SysBase = context->device->hardware->exec;
    if (resource->dma_bytes) {
        ULONG prepared = resource->dma_bytes;
        CachePostDMA((APTR)(context->device->vertex_dma.cpu + resource->offset / 4),
            &prepared, DMA_ReadFromRAM);
    }

    if (resource->span) {
        link = arena(context->device, generation->kind);
        while (*link != resource) {
            link = &(*link)->arena_next;
        }
        *link = resource->arena_next;
    }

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
    if (context->depth_allocation) {
        board->FreeCardMem(board, context->depth_allocation);
    }
    board->FreeCardMem(board, context->allocation);
}

static void releaseVertexDma(struct Intel3DDevice* device)
{
    if (device->vertex_dma_allocation) {
        struct Library* PCIEBase = device->hardware->pci;
        ReleaseDMAMemoryForBoard(device->hardware->device, device->vertex_dma_allocation,
            device->vertex_dma.bytes + 4095);
        device->vertex_dma_allocation = NULL;
        device->vertex_dma = (struct IntelRcsRegion){0};
    }
}

static void prepareVertexDma(struct Intel3DDevice* device)
{
    struct IntelGraphics* hardware = device->hardware;
    struct Library* PCIEBase = hardware->pci;
    struct ExecBase* SysBase = hardware->exec;
    ULONG size = upload_budget.vertices;
    ULONG allocation_size = size + 4095;
    UBYTE* allocation = AllocateDMAMemoryForBoard(hardware->device, allocation_size, 0);
    if (!allocation) {
        return;
    }

    ULONG raw = (ULONG)pci_logic_to_physic_addr(allocation, hardware->device);
    ULONG adjustment = (0UL - raw) & 4095;
    ULONG bus = raw + adjustment;
    UBYTE* data = allocation + adjustment;
    bool valid = raw && allocation_size - 1 <= ~raw && !((uintptr_t)data & (ALIGNMENT - 1));

    /* PPGTT identifies the GPU bus pages, independently of the 68k
     * pointer. Require a contiguous translation and a lossless inverse. */
    for (ULONG offset = 0; valid && offset < size; offset += 4096) {
        valid = (ULONG)pci_logic_to_physic_addr(data + offset, hardware->device) == bus + offset &&
            pci_physic_to_logic_addr((APTR)(bus + offset), hardware->device) == data + offset &&
            (ULONG)pci_logic_to_physic_addr(data + offset + 4095, hardware->device) == bus + offset + 4095;
    }

    if (valid) {
        ULONG prepared = size;
        /* Exec prepares the CPU mapping. The independent PCI translation
         * above supplies the address the GPU must use. */
        APTR cpu_physical = CachePreDMA(data, &prepared, DMA_ReadFromRAM);
        valid = cpu_physical && prepared == size;
        if (cpu_physical) {
            CachePostDMA(data, &prepared, DMA_ReadFromRAM);
        }
    }

    if (!valid) {
        ReleaseDMAMemoryForBoard(hardware->device, allocation, allocation_size);
        return;
    }

    device->vertex_dma_allocation = allocation;
    device->vertex_dma = (struct IntelRcsRegion){.cpu = (volatile uint32_t*)data, .physical = bus, .bytes = size};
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
        bool ready = !device->renderer.board || closeIntelRenderOwner(&device->renderer, POLLS);
        if (ready) {
            releaseVertexDma(device);
            prepareVertexDma(device);
            const struct IntelRcsRegion* dma = device->vertex_dma_allocation ? &device->vertex_dma : NULL;
            ready = openIntelRenderOwner(&device->renderer, device->hardware, device->scanout, board, &upload_budget,
                dma, POLLS);
            if (!ready && dma && !device->renderer.board) {
                releaseVertexDma(device);
                ready = openIntelRenderOwner(&device->renderer, device->hardware, device->scanout, board, &upload_budget,
                    NULL, POLLS);
            }
        }

        if (!ready) {
            board->FreeCardMem(board, context->allocation);
            FreeMem(context, sizeof(*context));
            return NULL;
        }
    }

    uintptr_t memory = ((uintptr_t)context->allocation + ALIGNMENT - 1) & ~(uintptr_t)(ALIGNMENT - 1);
    context->device = device;
    context->surface = (struct RenderInfo){.Memory = (APTR)memory, .BytesPerRow = pitch, .RGBFormat = format};
    context->target = (struct IntelP96Target){{INTEL_RESOURCE_TARGET, 1, destroyTarget},
        &context->surface, width, height, NULL};
    ++device->contexts;
    return context;
}

bool prepareIntelDepthTarget(struct Intel3DContext* context)
{
    if (!context || context->closing) {
        return false;
    }

    struct Intel3DDevice* device = context->device;
    struct BoardInfo* board = device->board;
    struct ExecBase* SysBase = device->hardware->exec;
    ObtainSemaphore(&board->BoardLock);
    if (!context->depth_allocation) {
        uint32_t size = intelDepthAllocationSize(context->target.width, context->target.height);
        APTR memory = board->AllocCardMem(board, size, FALSE, FALSE, 0, NULL, RGBFB_NONE);
        if (memory) {
            if (bindIntelDepthAttachment(&device->renderer.workspace.aperture, (uintptr_t)memory, size,
                    context->target.width, context->target.height, &context->attachments)) {
                context->depth_allocation = memory;
            } else {
                board->FreeCardMem(board, memory);
            }
        }
    }
    bool ready = context->depth_allocation != NULL;
    ReleaseSemaphore(&board->BoardLock);
    return ready;
}

static void keepProgramInstructions(struct Intel3DResource* resource)
{
    struct Intel3DDevice* device = resource->context->device;
    struct IntelP96Program* program = &resource->program;
    const struct IntelRcsRegion* instructions = &device->renderer.workspace.storage[INTEL_RENDER_PROGRAMS];
    size_t bytes = sizeIntelProgramInstructions(&program->linked);
    if (!instructions->cpu || !bytes || !reserveUpload(resource, INTEL_RENDER_PROGRAMS, bytes)) {
        return;
    }

    if (uploadIntelProgramInstructions(&program->linked, instructions->cpu + resource->offset / 4, bytes)) {
        program->instruction_offset = resource->offset;
        program->instruction_bytes = bytes;
    }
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
        } else {
            keepProgramInstructions(resource);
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

static bool allocVertexWords(struct Intel3DContext* context, uint32_t bytes, UWORD slots, ULONG index_count,
    ULONG maximum_index, struct IntelVertexUpload* upload)
{
    struct Intel3DDevice* device = context->device;
    const struct IntelRcsRegion* storage = &device->renderer.workspace.storage[INTEL_RENDER_VERTICES];
    if (bytes > storage->bytes) {
        return false;
    }

    unsigned width = maximum_index <= UINT8_MAX ? 1 : maximum_index <= UINT16_MAX ? 2 : 4;
    if (index_count > ((storage->bytes - bytes) & ~3UL) / width) {
        return false;
    }

    struct ExecBase* SysBase = device->hardware->exec;
    ObtainSemaphore(&device->renderer.lock);
    struct Intel3DResource* resource = newResource(context, INTEL_RESOURCE_VERTICES, 0);
    if (resource && !reserveUpload(resource, INTEL_RENDER_VERTICES, bytes + ((width * index_count + 3) & ~3UL))) {
        dropIntelGeneration(&resource->generation);
        resource = NULL;
    }

    if (resource) {
        resource->index_width = width;
        resource->index_count = index_count;
        resource->maximum_index = maximum_index;
        resource->vertices.address = device->renderer.workspace.maps[INTEL_RENDER_VERTICES].address + resource->offset;
        resource->vertices.bytes = bytes;
        resource->slots = slots;
        *upload = (struct IntelVertexUpload){ (void*)resource, storage->cpu + resource->offset / 4, width };
    }
    ReleaseSemaphore(&device->renderer.lock);
    return resource != NULL;
}

bool allocIntelVertexUpload(struct Intel3DContext* context, ULONG count, UWORD slots, ULONG index_count,
    ULONG maximum_index, struct IntelVertexUpload* upload)
{
    if (!context || context->closing || !count || !slots || slots > INTEL_PROGRAM_MAX_ATTRIBUTES ||
        count > UINT32_MAX / (16 * slots) || (index_count && maximum_index >= count)) {
        return false;
    }

    return allocVertexWords(context, count * 16 * slots, slots, index_count, maximum_index, upload);
}

bool publishIntelVertexUpload(struct Intel3DContext* context, const struct IntelVertexUpload* upload)
{
    if (!context->device->vertex_dma_allocation) {
        return true;
    }

    struct Intel3DResource* resource = (void*)upload->vertices;
    struct ExecBase* SysBase = context->device->hardware->exec;
    ULONG prepared = resource->span;

    APTR cpu_physical = CachePreDMA((APTR)upload->words, &prepared, DMA_ReadFromRAM);
    if (!cpu_physical || prepared != resource->span) {
        if (cpu_physical) {
            CachePostDMA((APTR)upload->words, &prepared, DMA_ReadFromRAM);
        }
        deleteResource(context, resource, INTEL_RESOURCE_VERTICES);
        return false;
    }

    resource->dma_bytes = prepared;
    return true;
}

#ifdef INTEL_GPU_DIAGNOSTICS
uint64_t intelVertexDmaAddress(const struct Intel3DContext* context)
{
    return context->device->vertex_dma.physical;
}
#endif

static void writeVertexWords(volatile uint32_t* destination, const VertexWord* source, uint32_t words)
{
    for (uint32_t i = 0; i < words; ++i) {
        destination[i] = intelGpuWord(source[i]);
    }
}

static struct Intel3DVertices* uploadVertices(struct Intel3DContext* context,
    const FLOAT* attributes, ULONG count, UWORD slots)
{
    struct IntelVertexUpload upload;
    if (!attributes || ((uintptr_t)attributes & 1) || !allocIntelVertexUpload(context, count, slots, 0, 0, &upload)) {
        return NULL;
    }

    writeVertexWords(upload.words, (const VertexWord*)attributes, count * slots * 4);
    return publishIntelVertexUpload(context, &upload) ? upload.vertices : NULL;
}

ULONG intelGeometryCacheBudget(struct Intel3DContext *context)
{
    /* Leave room for in-flight generations, clears and new client uploads. */
    return context->device->renderer.workspace.storage[INTEL_RENDER_VERTICES].bytes / 2;
}

static void deleteVertices(struct Intel3DContext* context, struct Intel3DVertices* vertices)
{
    deleteResource(context, (void*)vertices, INTEL_RESOURCE_VERTICES);
}

static struct Intel3DResource* allocCardImage(struct Intel3DContext* context, const struct IntelMipLayout* layout,
    enum IntelResourceKind kind, uintptr_t* memory)
{
    if (!layout->bytes || layout->bytes > UINT32_MAX - (ALIGNMENT - 1)) {
        return NULL;
    }

    reapCardImages(context);
    struct Intel3DDevice* device = context->device;
    struct ExecBase* SysBase = device->hardware->exec;
    struct BoardInfo* board = device->board;
    ObtainSemaphore(&board->BoardLock);
    APTR allocation = board->AllocCardMem(board, layout->bytes + ALIGNMENT - 1, FALSE, FALSE, 0, NULL, RGBFB_NONE);
    if (!allocation) {
        ReleaseSemaphore(&board->BoardLock);
        return NULL;
    }

    uintptr_t base = ((uintptr_t)allocation + ALIGNMENT - 1) & ~(uintptr_t)(ALIGNMENT - 1);
    unsigned width = layout->level[0].width, height = layout->level[0].height;
    struct IntelRenderOwner* owner = &device->renderer;
    struct IntelRenderSurface image;
    int index = bindIntelP96Image(&owner->workspace.aperture, base, layout->bytes,
        width, height, layout->levels, owner->limits.mocs_index, &image);

    struct Intel3DResource* resource = NULL;
    if (index >= 0 && image.pitch == layout->pitch && image.allocation_size == layout->bytes) {
        ObtainSemaphore(&owner->lock);
        bool render_target = kind == INTEL_RESOURCE_COLOR_IMAGE;
        resource = newResource(context, kind, render_target ? sizeof(struct IntelColorStorage) : 0);
        if (resource) {
            resource->card_allocation = allocation;
            resource->texture.mapping = INTEL_RENDER_PIXELS + index;
            resource->texture.levels = layout->levels;
            resource->texture.image = image;
            context->owns_card_images = true;
            *memory = base;

            if (render_target) {
                struct IntelColorStorage* storage = (void*)resource->binary;
                storage->surface = (struct RenderInfo){.Memory = (APTR)base, .BytesPerRow = layout->pitch,
                    .RGBFormat = RGBFB_R8G8B8A8};
                storage->target = (struct IntelP96Target){.image = &storage->surface, .width = width, .height = height,
                    .color_image = &resource->texture};
            }
        }
        ReleaseSemaphore(&owner->lock);
    }

    if (!resource) {
        board->FreeCardMem(board, allocation);
    }
    ReleaseSemaphore(&board->BoardLock);
    return resource;
}

bool intelMipImageUsesArena(const struct Intel3DContext* context, const struct IntelMipLayout* layout)
{
    return layout->bytes <= context->device->renderer.workspace.storage[INTEL_RENDER_TEXELS].bytes;
}

bool intelImageInTexelArena(const struct Intel3DImage* image)
{
    const struct Intel3DResource* resource = (const void*)image;
    return resource->texture.mapping == INTEL_RENDER_TEXELS;
}

static struct Intel3DResource* allocArenaImage(struct Intel3DContext* context, const struct IntelMipLayout* layout,
    uintptr_t* memory)
{
    struct IntelRenderOwner* owner = &context->device->renderer;
    struct Intel3DResource* resource = newResource(context, INTEL_RESOURCE_TEXTURE, 0);
    if (!resource) {
        return NULL;
    }

    if (!reserveUpload(resource, INTEL_RENDER_TEXELS, layout->bytes)) {
        dropIntelGeneration(&resource->generation);
        return NULL;
    }

    const struct IntelRcsMapping* map = &owner->workspace.maps[INTEL_RENDER_TEXELS];
    resource->texture.mapping = INTEL_RENDER_TEXELS;
    resource->texture.levels = layout->levels;
    resource->texture.image = (struct IntelRenderSurface){map->address + resource->offset, layout->bytes,
        layout->level[0].width, layout->level[0].height, layout->pitch, INTEL_RENDER_RGBA8, owner->limits.mocs_index};

    uint8_t descriptor[64];
    if (!encodeIntelMipImage(&resource->texture.image, layout->levels, descriptor)) {
        dropIntelGeneration(&resource->generation);
        return NULL;
    }

    const struct IntelRcsRegion* storage = &owner->workspace.storage[INTEL_RENDER_TEXELS];
    *memory = (uintptr_t)(storage->cpu + resource->offset / 4);
    return resource;
}

static struct Intel3DImage* uploadImage(struct Intel3DContext* context,
    const UBYTE* rgba, UWORD width, UWORD height, ULONG source_pitch)
{
    struct IntelMipLayout layout;
    if (!context || context->closing || !rgba || !intelMipLayout(width, height, 1, &layout) ||
        source_pitch < 4U * width || source_pitch > UINT32_MAX / height) {
        return NULL;
    }

    struct Intel3DDevice* device = context->device;
    struct ExecBase* SysBase = device->hardware->exec;
    bool use_arena = intelMipImageUsesArena(context, &layout);
    uintptr_t memory;
    struct Intel3DResource* resource;
    if (use_arena) {
        ObtainSemaphore(&device->renderer.lock);
        resource = allocArenaImage(context, &layout, &memory);
    } else {
        resource = allocCardImage(context, &layout, INTEL_RESOURCE_TEXTURE, &memory);
    }

    if (resource) {
        unsigned pitch_words = layout.pitch / sizeof(uint32_t);
        volatile uint32_t* output = (void*)memory;
        for (unsigned y = 0; y < height; ++y) {
            CopyMem((APTR)rgba, (APTR)output, 4U * width);
            for (unsigned x = width; x < pitch_words; ++x) {
                output[x] = 0;
            }
            if (y + 1U < height) {
                rgba += source_pitch;
            }
            output += pitch_words;
        }

        uint32_t padding = (layout.rows - height) * layout.pitch + ALIGNMENT;
        for (uint32_t i = 0; i < padding / sizeof(uint32_t); ++i) {
            output[i] = 0;
        }
    }

    if (use_arena) {
        ReleaseSemaphore(&device->renderer.lock);
    }
    return (void*)resource;
}

/* The caller owns a full CPU shadow. Publish a new immutable generation so
 * edits cannot affect old texture bytes still referenced by a queued draw. */
struct Intel3DImage* uploadIntelMipImage(struct Intel3DContext* context, const struct IntelMipLayout* layout,
    const UBYTE* packed)
{
    if (!context || context->closing || !packed || !layout) {
        return NULL;
    }

    struct Intel3DDevice* device = context->device;
    struct ExecBase* SysBase = device->hardware->exec;
    uintptr_t memory;
    if (intelMipImageUsesArena(context, layout)) {
        ObtainSemaphore(&device->renderer.lock);
        struct Intel3DResource* resource = allocArenaImage(context, layout, &memory);
        if (resource) {
            CopyMem((APTR)packed, (APTR)memory, layout->bytes);
        }
        ReleaseSemaphore(&device->renderer.lock);
        if (resource) {
            return (void*)resource;
        }
    }

    /* A referenced generation still owns its arena range even after its
     * GL image is deleted. Allocate elsewhere before evicting live images. */
    struct Intel3DResource* resource = allocCardImage(context, layout, INTEL_RESOURCE_TEXTURE, &memory);
    if (resource) {
        CopyMem((APTR)packed, (APTR)memory, layout->bytes);
    }
    return (void*)resource;
}

struct Intel3DImage* createIntelColorImage(struct Intel3DContext* context, unsigned width, unsigned height,
    const UBYTE* packed)
{
    struct IntelMipLayout layout;
    if (!context || context->closing || !packed || width > 4096 || height > 4096 ||
        !intelMipLayout(width, height, 1, &layout)) {
        return NULL;
    }

    uintptr_t memory;
    struct Intel3DResource* resource = allocCardImage(context, &layout, INTEL_RESOURCE_COLOR_IMAGE, &memory);
    if (resource) {
        struct ExecBase* SysBase = context->device->hardware->exec;
        CopyMem((APTR)packed, (APTR)memory, layout.bytes);
    }
    return (void*)resource;
}

const struct RenderInfo* intelColorImageSurface(struct Intel3DContext* context, struct Intel3DImage* image)
{
    struct Intel3DResource* resource = (void*)image;
    if (!context || !resource || !resource->live || resource->generation.kind != INTEL_RESOURCE_COLOR_IMAGE ||
        resource->context != context) {
        return NULL;
    }
    return &((struct IntelColorStorage*)(void*)resource->binary)->surface;
}

static struct IntelP96Target* imageTarget(struct Intel3DContext* context, struct Intel3DImage* image)
{
    if (!image) return &context->target;
    if (!intelColorImageSurface(context, image)) return NULL;
    struct Intel3DResource* resource = (void*)image;
    return &((struct IntelColorStorage*)(void*)resource->binary)->target;
}

static void deleteImage(struct Intel3DContext* context, struct Intel3DImage* image)
{
    if (intelColorImageSurface(context, image)) {
        deleteResource(context, (void*)image, INTEL_RESOURCE_COLOR_IMAGE);
    } else {
        deleteResource(context, (void*)image, INTEL_RESOURCE_TEXTURE);
    }

    if (context && context->owns_card_images) {
        reapCardImages(context);
    }
}

static bool ownsResource(const struct Intel3DContext* context, const struct Intel3DResource* resource,
    enum IntelResourceKind kind)
{
    return resource && resource->context == context && resource->generation.kind == kind && resource->live;
}

uint64_t queueIntelColorRaster(struct Intel3DContext* context, struct Intel3DImage* output, const struct Intel3DDraw* draw,
    const struct IntelRasterOptions* raster)
{
    if (!context || context->closing || !draw || draw->sampler_count > INTEL_PROGRAM_MAX_SAMPLERS ||
        (draw->sampler_count && !draw->samplers)) {
        return 0;
    }

    struct IntelP96Target* target = imageTarget(context, output);
    if (!target || (output && (draw->flip_y || (raster && (raster->tests.depth_test || raster->tests.stencil_test))))) {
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
        if ((!ownsResource(context, image, INTEL_RESOURCE_TEXTURE) && !ownsResource(context, image, INTEL_RESOURCE_COLOR_IMAGE)) ||
            sampler->wrap_s > INTEL_3D_CLAMP || sampler->wrap_t > INTEL_3D_CLAMP) {
            return 0;
        }

        samplers[i] = (struct IntelP96Sampler){&image->texture,
            {(enum IntelTextureAddress)sampler->wrap_s, (enum IntelTextureAddress)sampler->wrap_t,
                sampler->linear_min, sampler->linear_mag, raster ? raster->mip_modes[i] : 0,
                raster && raster->mip_modes[i] && image->texture.levels ? image->texture.levels - 1 : 0}};
    }

    struct IntelRenderOwner* owner = &context->device->renderer;
    const struct IntelVertexDraw attributes = {.first = draw->first, .count = draw->count,
        .index_address = vertices->vertices.address + vertices->vertices.bytes,
        .index_width = vertices->index_width, .index_count = vertices->index_count, .maximum_index = vertices->maximum_index,
        .stride = 16 * vertices->slots, .mocs_index = owner->limits.mocs_index,
        .primitive = INTEL_DRAW_TRIANGLES, .elements = elements, .element_count = vertices->slots,
        .x0 = draw->x0, .x1 = draw->x1, .y0 = draw->y0, .y1 = draw->y1,
        .raster = raster, .depth_attachment = raster && (raster->tests.depth_test || raster->tests.stencil_test) ?
            &context->attachments : NULL};
    const struct IntelDrawConstants constants = {
        {draw->uniforms[0], draw->uniforms[1]}, {draw->uniform_words[0], draw->uniform_words[1]}};
    uint64_t ticket = queueIntelP96Draw(owner, target, &program->program, &vertices->vertices,
        &attributes, samplers, draw->sampler_count, &constants, draw->flip_y);
    if (ticket) {
        context->last = ticket;
    }
    return ticket;
}

uint64_t queueIntelRaster(struct Intel3DContext* context, const struct Intel3DDraw* draw,
    const struct IntelRasterOptions* raster)
{
    return queueIntelColorRaster(context, NULL, draw, raster);
}

static uint64_t queueDraw(struct Intel3DContext* context, const struct Intel3DDraw* draw)
{
    return queueIntelRaster(context, draw, NULL);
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
    if (context->owns_card_images) {
        reapCardImages(context);
    }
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

#ifdef INTEL_GPU_DIAGNOSTICS
/*
 * Read the submitted queue only with the owning card and its existing
 * forcewake. Keep the engine live while the caller waits between snapshots.
 */
static void snapshotIntelProgress(struct Intel3DContext* context, ULONG out[20])
{
    struct IntelRenderOwner* owner = &context->device->renderer;
    struct ExecBase* SysBase = context->device->hardware->exec;

    ObtainSemaphore(&owner->lock);
    out[0] = intelFenceTime(context->device->hardware);
    out[1] = owner->queue.sequence;
    out[2] = owner->queue.pending;
    out[3] = owner->queue.tail;
    out[4] = (ULONG)owner->streams.issued;
    out[5] = (ULONG)owner->streams.completed;
    out[6] = owner->streams.running;
    out[7] = owner->streams.lost;
    if (owner->queue.storage.cpu) {
        unsigned fence = (INTEL_RCS_CONTEXT_PAGES + 1U) * 1024U;
        out[8] = intelGpuWord(owner->queue.storage.cpu[fence]);
        out[9] = intelGpuWord(owner->queue.storage.cpu[fence + 1U]);
    }

    if (owner->engine.render.requested && owner->regs.read) {
        struct IntelRcsRegisters* regs = &owner->regs;
        out[10] = regs->read(regs->owner, 0x2034); /* RING_HEAD */
        out[11] = regs->read(regs->owner, 0x2030); /* RING_TAIL */
        out[12] = regs->read(regs->owner, 0x2074); /* ACTHD */
        out[13] = regs->read(regs->owner, 0x2140); /* BBADDR */
        out[14] = regs->read(regs->owner, 0x2234); /* execlist status */
        out[15] = regs->read(regs->owner, 0x23a0); /* CSB pointers */
        if (owner->engine.power && owner->engine.power->domain[INTEL_WAKE_GT].users &&
            (regs->read(regs->owner, 0x130044) & 1U)) {
            out[16] = regs->read(regs->owner, 0x4094); /* GEN8_RING_FAULT_REG */
            out[17] = 1;
        }
        out[18] = regs->read(regs->owner, 0x2348); /* PS invocation count low */
        out[19] = regs->read(regs->owner, 0x2350); /* PS depth count low */
    }
    ReleaseSemaphore(&owner->lock);
}

struct IntelFailedBatch {
    ULONG ticket, address, bytes, draws, first, ringGpu, tail;
    ULONG ring[1024], batch[1024];
};

static void snapshotBatch(struct Intel3DContext* context, struct IntelFailedBatch* data)
{
    struct IntelRenderOwner* o = &context->device->renderer;
    struct ExecBase* SysBase = context->device->hardware->exec;
    ObtainSemaphore(&o->lock);
    if (o->streams.used && o->streams.first < o->streams.capacity && o->queue.storage.cpu) {
        const struct IntelDrawStream* f = &o->streams.streams[o->streams.first];
        data->first = o->streams.first;
        data->ticket = f->ticket;
        data->draws = f->count;
        data->address = o->queue.mappings[f->mapping].address;
        data->ringGpu = o->queue.storage.ggtt + INTEL_RCS_CONTEXT_PAGES * 4096;
        data->tail = o->queue.tail;
        if (f->upload.cpu && f->words <= 1024 && f->words <= f->upload.bytes / 4) {
            data->bytes = 4 * f->words;
            for (unsigned i = 0; i < f->words; ++i) data->batch[i] = f->upload.cpu[i];
        }
        for (unsigned i = 0; i < 1024; ++i) data->ring[i] = o->queue.storage.cpu[INTEL_RCS_CONTEXT_PAGES * 1024 + i];
    }
    ReleaseSemaphore(&o->lock);
}

#endif

static BOOL present(struct Intel3DContext* context, const struct RenderInfo* destination,
    WORD sx, WORD sy, WORD dx, WORD dy, WORD width, WORD height)
{
    if (!context || context->closing || !destination ||
        destination->RGBFormat != context->surface.RGBFormat || sx < 0 || sy < 0 || dx < 0 || dy < 0 ||
        width <= 0 || height <= 0 || (unsigned)sx + width > context->target.width ||
        (unsigned)sy + height > context->target.height) {
        return FALSE;
    }

#ifdef INTEL_GPU_DIAGNOSTICS
    ULONG start = intelFenceTime(context->device->hardware);
#endif
    if (finish(context)) {
        return copyIntelBltRect(context->device->board, &context->surface, destination,
            sx, sy, dx, dy, width, height, context->surface.RGBFormat, INTEL_BLT_RENDER_TARGET) == INTEL_BLT_COPY_RETIRED;
    }

#ifdef INTEL_GPU_DIAGNOSTICS
    struct ExecBase* SysBase = context->device->hardware->exec;
    struct DosLibrary* DOSBase = (void*)OpenLibrary("dos.library", 37);
    if (DOSBase) {
        ULONG header[4] = {start, context->device->hardware->frequency,
            (LONG)SysBase->TDNestCnt, (LONG)SysBase->IDNestCnt};
        static const UWORD delays[] = {0, 5, 45, 100};
        ULONG samples[4][20] = {{0}};
        struct IntelFailedBatch* stream = AllocMem(sizeof(*stream), MEMF_PUBLIC | MEMF_CLEAR);
        for (unsigned i = 0; i < 4; ++i) {
            if (delays[i]) {
                if (SysBase->TDNestCnt >= 0 || SysBase->IDNestCnt >= 0) break;
                Delay(delays[i]);
            }
            snapshotIntelProgress(context, samples[i]);
            if (!i && stream) snapshotBatch(context, stream);
        }

        BPTR file = Open("T:IntelFenceProgress", MODE_NEWFILE);
        if (file) {
            Write(file, header, sizeof(header));
            Write(file, samples, sizeof(samples));
            Close(file);
        }
        if (stream) {
            file = Open("T:IntelFailedBatch", MODE_NEWFILE);
            if (file) {
                Write(file, stream, sizeof(*stream));
                Close(file);
            }
            FreeMem(stream, sizeof(*stream));
        }
        CloseLibrary((struct Library*)DOSBase);
    }
#endif
    return FALSE;
}

static struct Intel3DResource* uploadClearTriangle(struct Intel3DContext* context, ULONG rgba)
{
    uint32_t color = __builtin_bswap32(rgba);
    const VertexWord triangle[] = {
        0xbf800000, 0xbf800000, 0, 0x3f800000, color,
        0x40400000, 0xbf800000, 0, 0x3f800000, color,
        0xbf800000, 0x40400000, 0, 0x3f800000, color
    };
    struct IntelVertexUpload upload;
    if (!allocVertexWords(context, sizeof(triangle), 0, 0, 0, &upload)) {
        return NULL;
    }

    writeVertexWords(upload.words, triangle, sizeof(triangle) / sizeof(triangle[0]));
    return publishIntelVertexUpload(context, &upload) ? (void*)upload.vertices : NULL;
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
        struct IntelP96Target* target = imageTarget(context, clear->image);
        if (!target || !clear->width || !clear->height || (unsigned)clear->x + clear->width > target->width ||
            (unsigned)clear->y + clear->height > target->height ||
            (clear->image && clear->raster && (clear->raster->tests.depth_test || clear->raster->tests.stencil_test))) {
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
            keepProgramInstructions(context->solid);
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
            .raster = clear->raster,
            .separate_clear_passes = clear->raster && clear->raster->color_mask &&
                (clear->raster->tests.depth_test || clear->raster->tests.stencil_test),
            .depth_attachment = clear->raster && (clear->raster->tests.depth_test || clear->raster->tests.stencil_test) ? &context->attachments : NULL,
            .x0 = clear->x, .y0 = clear->y, .x1 = clear->x + clear->width, .y1 = clear->y + clear->height
        };
        draws[prepared] = (struct IntelP96Draw){
            .target = imageTarget(context, clear->image), .program = &context->solid->program,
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
    const struct Intel3DClearRect clear = {x, y, width, height, rgba, NULL, NULL};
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
    if (last) {
        releaseVertexDma(device);
    } else {
        ReleaseSemaphore(&device->renderer.lock);
    }
    freeCardImages(context, context->retired_card_images);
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
