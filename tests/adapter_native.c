/* SPDX-License-Identifier: MPL-2.0
 * Use the real native finish/target accessors with a retired render queue. */
#include "src/programmable.c"

struct Intel3DContext* nativeFixture(const struct RenderInfo* surface, BOOL ready)
{
    static struct Intel3DDevice card;
    static struct Intel3DContext native;

    card.renderer.ready = ready;
    native.device = &card;
    native.surface = *surface;
    native.target = (struct IntelP96Target){.image=&native.surface,.width=4,.height=3};
    return &native;
}
#include "src/intel_draw.h"
#include <string.h>

static struct Intel3DContext test_context;
static struct Intel3DDevice test_device;
static struct IntelGraphics hardware;
static struct BoardInfo test_board;
static unsigned char pixel_store[65536 + 4095];
static uint32_t storage[INTEL_RENDER_PIXELS][8192];
static UBYTE dma_store[8192 + 4095];
static unsigned long allocation_count, release_count, reg_calls;
static APTR last_allocation;

static APTR mockAlloc(struct BoardInfo* bi asm("a0"), ULONG size asm("d0"), BOOL force asm("d1"),
    BOOL system asm("d2"), ULONG pitch asm("d3"), struct ModeInfo* mode asm("a1"), RGBFTYPE format asm("d7"))
{
    (void)bi; (void)force; (void)system; (void)pitch; (void)mode; (void)format;
    if (size>4000 || allocation_count>=5) return NULL;
    last_allocation=(void*)(test_device.renderer.workspace.aperture.cpu+4096*(1+allocation_count++)+1);
    return last_allocation;
}
static BOOL mockFree(struct BoardInfo* bi asm("a0"), APTR base asm("a1"))
{
    (void)bi; (void)base; ++release_count;
    return TRUE;
}
static uint32_t regRead(void* p,uint32_t reg) { (void)p; (void)reg; ++reg_calls; return 0; }
static void regWrite(void* p,uint32_t reg,uint32_t v) { (void)p; (void)reg; (void)v; ++reg_calls; }
struct Intel3DContext* adapterContext(struct ExecBase* SysBase)
{
    struct IntelRenderOwner* o=&test_device.renderer;
    struct IntelRenderWorkspace* w=&o->workspace;
    test_device.board=&test_board;
    test_device.hardware=&hardware; hardware.exec=SysBase;
    test_board.AllocCardMem=mockAlloc; test_board.FreeCardMem=mockFree;
    InitSemaphore(&test_board.BoardLock); InitSemaphore(&o->lock);
    test_context.device=&test_device; o->service.exec=SysBase;
    uintptr_t base=((uintptr_t)pixel_store+4095)&~(uintptr_t)4095;
    if (!initIntelP96Aperture(&w->aperture,base,0x500000,65536,0x900000,61440,4096)) return NULL;
    for (unsigned i=0;i<INTEL_RENDER_PIXELS;++i) {
        w->maps[i]=(struct IntelRcsMapping){0x200000+65536*i,0x300000+65536*i,sizeof(storage[i]),i==INTEL_RENDER_SYNC};
        w->storage[i]=(struct IntelRcsRegion){storage[i],0x400000+65536*i,w->maps[i].physical,sizeof(storage[i])};
    }
    w->maps[INTEL_RENDER_PIXELS]=w->aperture.pixels[0];
    w->map_count=INTEL_RENDER_PIXELS+1;
    o->limits=(struct IntelUrbLimits){32768,128*1024,64,1856,336,64,2};
    o->queue=(struct IntelRcsQueue){.enabled=true,.pinned=true,.initial_state=INTEL_CONTEXT_SAVED,
        .storage={.cpu=storage[0]},.mappings=w->maps,.mapping_count=w->map_count,.state_mapping=INTEL_RENDER_INITIAL,.uncached_mocs=2};
    for (unsigned i = 0; i < INTEL_RENDER_DRAW_HEAPS; ++i) {
        unsigned map = INTEL_RENDER_FIRST_HEAP + i;
        o->heaps[i] = (struct IntelDrawHeap){map, w->storage[map]};
    }

    for (unsigned i = 0; i < INTEL_RENDER_STREAMS; ++i) {
        unsigned map = INTEL_RENDER_FIRST_STREAM + i;
        o->frames[i] = (struct IntelDrawStream){.mapping = map, .records = o->records[i],
            .capacity = INTEL_RENDER_DRAWS_PER_STREAM, .upload = w->storage[map]};
    }
    o->regs=(struct IntelRcsRegisters){NULL,regRead,regWrite};
    o->ready = initIntelDrawStreams(&o->streams, &o->queue, &o->regs, o->frames, INTEL_RENDER_STREAMS,
        o->heaps, INTEL_RENDER_DRAW_HEAPS);
    test_context.surface=(struct RenderInfo){.Memory=(void*)base,.BytesPerRow=64,.RGBFormat=RGBFB_R8G8B8A8};
    test_context.target=(struct IntelP96Target){.generation={INTEL_RESOURCE_TARGET,1,destroyTarget},
        .image=&test_context.surface,.width=16,.height=12};
    return o->ready ? &test_context : NULL;
}
unsigned long adapterMetric(unsigned n)
{
    if(n==0) return allocation_count;
    if(n==1) return release_count;
    if(n==2) return reg_calls;
    return test_device.renderer.streams.issued;
}
unsigned fixtureWord(unsigned heap,unsigned offset)
{
    return intelGpuWord(test_device.renderer.heaps[heap].upload.cpu[offset/4]);
}
void retireRecorded(void)
{
    /* Recording fixture only. Retire the captured leases without executing a GPU. */
    struct IntelRenderOwner* o=&test_device.renderer;
    if(o->streams.running) return;
    for(unsigned i=0;i<o->streams.used;++i) {
        struct IntelDrawStream* f = &o->frames[(o->streams.first + i) % INTEL_RENDER_STREAMS];
        for(unsigned j=0;j<f->count;++j) f->records[j].lease.release(f->records[j].lease.snapshot);
        f->count=0;f->words=0;f->sealed=false;f->ticket=0;
    }
    o->streams.first=0; o->streams.used=0;
    o->streams.completed=o->streams.issued;
    test_context.last=0;
    reapCardImages(&test_context);
}

static void unexpectedDestroy(struct IntelResourceGeneration* generation)
{
    (void)generation;
    ++reg_calls;
}

/* Force a mipmapped texture out of the arena without using extra fixture VRAM. */
int checkCardTexture(void)
{
    struct Intel3DContext* context = &test_context;
    struct IntelRenderOwner* owner = &test_device.renderer;
    owner->workspace.storage[INTEL_RENDER_TEXELS].bytes = 256;

    struct IntelMipLayout layout;
    UBYTE pixels[1024];
    if (!intelMipLayout(8, 8, 2, &layout) || layout.bytes > sizeof(pixels) ||
        intelMipImageUsesArena(context, &layout)) {
        return 20;
    }

    for (unsigned i = 0; i < layout.bytes; ++i) {
        pixels[i] = (UBYTE)(i * 13);
    }
    struct Intel3DImage* image = uploadIntelMipImage(context, &layout, pixels);
    struct Intel3DResource* resource = (void*)image;
    uintptr_t base = ((uintptr_t)last_allocation + 63) & ~(uintptr_t)63;
    if (!resource || allocation_count != 1 || release_count || test_device.images ||
        resource->texture.mapping != INTEL_RENDER_PIXELS ||
        resource->texture.levels != layout.levels ||
        resource->texture.image.allocation_size != layout.bytes ||
        memcmp((const void*)base, pixels, layout.bytes)) {
        return 20;
    }

    struct IntelResourceGeneration program = {.kind = INTEL_RESOURCE_PROGRAM, .references = 1,
        .destroy = unexpectedDestroy};
    struct IntelResourceGeneration vertices = {.kind = INTEL_RESOURCE_VERTICES, .references = 1,
        .destroy = unexpectedDestroy};
    const struct IntelDrawResources draw = {.program = &program, .vertices = &vertices,
        .target = &context->target.generation, .texture_count = 1, .textures = {&resource->generation}};
    struct IntelHeldResources held = {0};
    if (!holdIntelDrawResources(&held, &draw)) {
        return 20;
    }

    deleteImage(context, image);
    if (release_count || resource->generation.references != 1 || resource->live) {
        return 20;
    }

    releaseIntelDrawResources(&held);
    reapCardImages(context);
    return release_count == 1 && !reg_calls && program.references == 1 && vertices.references == 1 &&
        !context->resources && !context->retired_card_images ? 0 : 20;
}

int checkTexturePressure(void)
{
    struct Intel3DContext* context = &test_context;
    struct IntelRenderOwner* owner = &test_device.renderer;
    struct IntelMipLayout layout;
    UBYTE pixels[1024];

    if (!intelMipLayout(8, 8, 2, &layout) || layout.bytes > sizeof(pixels)) {
        return 20;
    }

    /* Both images fit alone. Their immutable generations must coexist. */
    struct IntelRcsRegion* arena = &owner->workspace.storage[INTEL_RENDER_TEXELS];
    arena->bytes = layout.bytes;
    memset(pixels, 0x3a, layout.bytes);
    struct Intel3DImage* first = uploadIntelMipImage(context, &layout, pixels);
    if (!first || !intelImageInTexelArena(first) || allocation_count || release_count) {
        return 20;
    }

    memset(pixels, 0xb5, layout.bytes);
    struct Intel3DImage* second = uploadIntelMipImage(context, &layout, pixels);
    if (!second || intelImageInTexelArena(second) || allocation_count != 1 || release_count ||
        memcmp((const void*)(((uintptr_t)last_allocation + 63) & ~(uintptr_t)63), pixels, layout.bytes)) {
        return 20;
    }

    memset(pixels, 0x3a, layout.bytes);
    if (memcmp((const void*)arena->cpu, pixels, layout.bytes)) {
        return 20;
    }

    deleteImage(context, second);
    deleteImage(context, first);
    return release_count == 1 && !context->resources && !test_device.images ? 0 : 20;
}

static bool usesResidentKernel(const struct Intel3DResource* program)
{
    const struct IntelRenderOwner* owner = &test_device.renderer;
    const struct IntelDrawStream* stream = &owner->frames[0];
    const struct IntelRcsMapping* map = &owner->workspace.maps[INTEL_RENDER_PROGRAMS];
    const volatile uint32_t* words = stream->upload.cpu;
    const uint32_t instruction_base = (uint32_t)map->address | owner->limits.mocs_index << 5 | 1;
    bool base = false;
    bool vertex = false;
    for (unsigned i = 0; i + 15 < stream->words; ++i) {
        switch (intelGpuWord(words[i])) {
            case 0x61010011:
                base = intelGpuWord(words[i + 10]) == instruction_base &&
                    intelGpuWord(words[i + 11]) == (uint32_t)(map->address >> 32) &&
                    intelGpuWord(words[i + 15]) == (map->bytes | 1);
                break;
            case 0x78100007:
                vertex = intelGpuWord(words[i + 1]) == program->program.instruction_offset &&
                    !intelGpuWord(words[i + 2]);
                break;
        }
    }
    return base && vertex;
}

static int checkVertexEncoding(bool resident)
{
    struct Intel3DContext* context = &test_context;
    struct Intel3DResource* program = newResource(context, INTEL_RESOURCE_PROGRAM, 0);
    if (!program) {
        return 20;
    }

    program->program.linked = *intelRcsColorProgram();
    program->program.linked.attribute_mask = 1;
    program->program.linked.vertex_element_count = 1;
    const uint32_t guard = 0xe577debb;
    storage[INTEL_RENDER_FIRST_HEAP][3072] = guard;
    if (resident) {
        struct Intel3DResource* first = newResource(context, INTEL_RESOURCE_PROGRAM, 0);
        if (!first) {
            return 20;
        }

        first->program.linked = program->program.linked;
        keepProgramInstructions(first);
        keepProgramInstructions(program);
        deleteProgram(context, (void*)first);
        if (!program->program.instruction_offset || !program->program.instruction_bytes ||
            test_device.programs != program ||
            memcmp((const UBYTE*)storage[INTEL_RENDER_PROGRAMS] + program->program.instruction_offset,
                program->program.linked.vs.code, program->program.linked.vs.size)) {
            return 20;
        }
    }

    const struct IntelDrawTarget target = {.program = 1, .width = 16, .height = 12,
        .api = &intel3DInterface, .context = context, .executable = (void*)program,
        .layout = &program->program.linked, .exec = test_device.hardware->exec};
    static const int8_t vertices[] = {-128, 127, 0, 127, -127, 0};
    static const UBYTE elements[] = {4, 2, 3, 3, 2, 4};
    const struct IntelDrawBuffer buffers[] = {
        {1, (const UBYTE*)vertices, sizeof(vertices)},
        {2, elements, sizeof(elements)}
    };
    const struct IntelDrawInput input = {.buffers = buffers, .count = 2};
    const struct RTG3DVertexAttrib attrib = {.buffer = 1, .location = 0, .components = 2,
        .type = 0x1400, .normalized = TRUE};
    const struct RTG3DBindings bindings = {.size = sizeof(bindings), .attribs = &attrib, .attribCount = 1};
    const struct RTG3DRasterState raster = {.size = sizeof(raster), .viewport = {0, 0, 16, 12},
        .depthFar = 1, .colorWriteMask = 15};
    struct RTG3DDraw draw = {.program = 1, .bindings = &bindings, .raster = &raster,
        .primitive = 4, .count = 6, .instanceCount = 1, .indexBuffer = 2, .indexType = 0x1401, .baseVertex = -2};

    uint64_t ticket;
    if (queueIntelCommand(&target, &draw, &input, &ticket) != RTG3D_OK || !ticket ||
        !test_device.vertices) {
        return 20;
    }
    if (resident && (!usesResidentKernel(program) || storage[INTEL_RENDER_FIRST_HEAP][3072] != guard)) {
        return 20;
    }

    unsigned offset = test_device.vertices->offset / 4;
    const volatile uint32_t* words = test_device.renderer.workspace.storage[INTEL_RENDER_VERTICES].cpu + offset;
    static const uint32_t expected[] = {
        0xbf800000, 0x3f800000, 0, 0x3f800000,
        0, 0x3f800000, 0, 0x3f800000,
        0xbf800000, 0, 0, 0x3f800000,
        0x01010002, 0x00000200
    };
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        if (intelGpuWord(words[i]) != expected[i]) {
            return 20;
        }
    }

    draw.baseVertex = -3;
    if (queueIntelCommand(&target, &draw, &input, &ticket) != RTG3D_INVALID || ticket) {
        return 20;
    }

    retireRecorded();
    draw.indexBuffer = 0;
    draw.indexType = 0;
    draw.baseVertex = 0;
    draw.count = 3;
    if (queueIntelCommand(&target, &draw, &input, &ticket) != RTG3D_OK || !ticket || !test_device.vertices) {
        return 20;
    }

    words = test_device.renderer.workspace.storage[INTEL_RENDER_VERTICES].cpu + test_device.vertices->offset / 4;
    for (unsigned i = 0; i < 12; ++i) {
        if (intelGpuWord(words[i]) != expected[i]) {
            return 20;
        }
    }

    if (!resident) {
        retireRecorded();
        const uint32_t values[3][4] = {
            {0x3f800000, 0x80000000, 0x3f000000, 0x40800000},
            {0xbf000000, 0x42800000, 0x80000001, 0xbf800000},
            {0x40000000, 0x40400000, 0x40800000, 0x40a00000}
        };
        UBYTE unaligned[sizeof(values) + 3];
        for (unsigned row = 0; row < 3; ++row) {
            memcpy(unaligned + 1 + row * 17, values[row], sizeof(values[row]));
        }

        const struct IntelDrawBuffer float_buffer = {1, unaligned, sizeof(unaligned)};
        const struct IntelDrawInput float_input = {.buffers = &float_buffer, .count = 1};
        struct RTG3DVertexAttrib float_attrib = {.buffer = 1, .location = 0, .type = 0x1406, .offset = 1, .stride = 17};
        const struct RTG3DBindings float_bindings = {.size = sizeof(float_bindings), .attribs = &float_attrib, .attribCount = 1};
        draw.bindings = &float_bindings;
        for (unsigned n = 1; n <= 4; ++n) {
            float_attrib.components = n;
            if (queueIntelCommand(&target, &draw, &float_input, &ticket) != RTG3D_OK || !ticket || !test_device.vertices) {
                return 20;
            }

            words = test_device.renderer.workspace.storage[INTEL_RENDER_VERTICES].cpu + test_device.vertices->offset / 4;
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned column = 0; column < 4; ++column) {
                    uint32_t bits = column < n ? values[row][column] : column == 3 ? 0x3f800000 : 0;
                    if (intelGpuWord(words[row * 4 + column]) != bits) {
                        return 20;
                    }
                }
            }
            retireRecorded();
        }
    }

    deleteProgram(context, (void*)program);
    if (resident && test_device.programs != program) {
        return 20;
    }

    retireRecorded();
    return !context->resources && !test_device.vertices && !test_device.programs ? 0 : 20;
}

int checkDirectVertices(void)
{
    return checkVertexEncoding(false);
}

int checkResidentKernels(void)
{
    return checkVertexEncoding(true);
}

int checkVertexDma(void)
{
    struct Intel3DContext* context = &test_context;
    struct ExecBase* SysBase = test_device.hardware->exec;
    enum { PAGE = 4096, CARD_BYTES = 16 * 1024 * 1024 };
    const struct IntelUploadBudget budget = {.instructions = PAGE, .vertices = PAGE, .texels = PAGE, .programs = PAGE};
    uint32_t local_bytes = sizeIntelRenderWorkspace(&budget, CARD_BYTES, true);
    uint32_t original_bytes = sizeIntelRenderWorkspace(&budget, CARD_BYTES, false);
    if (!local_bytes || original_bytes != local_bytes + PAGE) {
        return 20;
    }

    APTR allocation = AllocMem(local_bytes + PAGE - 1, MEMF_PUBLIC);
    if (!allocation) {
        return 20;
    }

    uintptr_t base = ((uintptr_t)allocation + PAGE - 1) & ~(uintptr_t)(PAGE - 1);
    const struct IntelRcsRegion local = {.cpu = (volatile uint32_t*)base,
        .ggtt = PAGE, .physical = 0x200000 + PAGE, .bytes = local_bytes};
    uintptr_t dma_base = ((uintptr_t)dma_store + PAGE - 1) & ~(uintptr_t)(PAGE - 1);
    const struct IntelRcsRegion dma = {.cpu = (volatile uint32_t*)dma_base, .physical = 0x80000000, .bytes = PAGE};
    struct IntelRenderWorkspace workspace;
    bool valid = arrangeIntelRenderWorkspace(&workspace, &budget, &local, &dma,
        base - PAGE, 0, 0x200000, CARD_BYTES) &&
        workspace.storage[INTEL_RENDER_VERTICES].cpu == dma.cpu &&
        workspace.maps[INTEL_RENDER_VERTICES].physical == dma.physical &&
        !workspace.maps[INTEL_RENDER_VERTICES].writable &&
        workspace.storage[INTEL_RENDER_TEXELS].cpu == workspace.tables.cpu + workspace.tables.bytes / 4 &&
        workspace.aperture.pixels[0].bytes == PAGE &&
        buildIntelRcsTables(&workspace.tables, workspace.maps, workspace.map_count);
    FreeMem(allocation, local_bytes + PAGE - 1);
    if (!valid) {
        return 20;
    }

    struct IntelRenderWorkspace* render = &test_device.renderer.workspace;
    render->storage[INTEL_RENDER_VERTICES] = dma;
    render->maps[INTEL_RENDER_VERTICES].physical = dma.physical;
    render->maps[INTEL_RENDER_VERTICES].bytes = dma.bytes;
    test_device.vertex_dma = dma;
    test_device.vertex_dma_allocation = (APTR)dma.cpu;
    int result = checkVertexEncoding(true);
    test_device.vertex_dma_allocation = NULL;
    test_device.vertex_dma = (struct IntelRcsRegion){0};

    return result || context->resources ? 20 : 0;
}
