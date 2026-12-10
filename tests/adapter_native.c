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
#include <string.h>

static struct Intel3DContext test_context;
static struct Intel3DDevice test_device;
static struct IntelGraphics hardware;
static struct BoardInfo test_board;
static unsigned char pixel_store[65536 + 4095];
static uint32_t storage[INTEL_RENDER_PIXELS][8192];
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
    unsigned heaps[]={INTEL_RENDER_COMMANDS,INTEL_RENDER_HEAP1,INTEL_RENDER_HEAP2,INTEL_RENDER_HEAP3};
    for (unsigned i=0;i<4;++i) o->heaps[i]=(struct IntelDrawHeap){heaps[i],w->storage[heaps[i]]};
    for (unsigned i=0;i<2;++i) {
        unsigned map=INTEL_RENDER_STREAM0+i;
        o->frames[i]=(struct IntelDrawStream){.mapping=map,.records=o->records[i],.capacity=2,.upload=w->storage[map]};
    }
    o->regs=(struct IntelRcsRegisters){NULL,regRead,regWrite};
    o->ready=initIntelDrawStreams(&o->streams,&o->queue,&o->regs,o->frames,2,o->heaps,4);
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
        struct IntelDrawStream* f=&o->frames[(o->streams.first+i)%2];
        for(unsigned j=0;j<f->count;++j) f->records[j].lease.release(f->records[j].lease.snapshot);
        f->count=0;f->words=0;f->sealed=false;f->ticket=0;
    }
    o->streams.first=0; o->streams.used=0;
    o->streams.completed=o->streams.issued;
    test_context.last=0;
    reapColors(&test_context);
}
