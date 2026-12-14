/* SPDX-License-Identifier: MPL-2.0 */
#include <stdio.h>
#include <string.h>
#include "render_drawable.h"
#include "mip_layout.h"
#include "render_resources.h"
#include "render_fill.h"
#include "render_memory.h"
#include "texture-kernels.h"

static unsigned checks, destroys;
#define CHECK(test) do { ++checks; if (!(test)) { printf("Failed %u at %u: %s\n", checks, __LINE__, #test); return 20; } } while (0)

static uint32_t upload[4096];
static void destroy(struct IntelResourceGeneration* generation)
{
    if (!generation->references) {
        ++destroys;
    }
}

static uint32_t word(unsigned index)
{
    return intelGpuWord(upload[index]);
}

static int verify(void)
{
    struct IntelP96Aperture aperture;
    CHECK(initIntelP96Aperture(&aperture,0x100000,0x400000,16384,0x900000,8192,4096));
    struct IntelRenderSurface named;
    CHECK(bindIntelP96Image(&aperture,0x100040,1088,27,5,1,2,&named)==0);
    CHECK(named.pitch==128 && named.allocation_size==1088 && named.gpu_address==0x900040);
    struct IntelRenderSurface other;
    CHECK(bindIntelP96Image(&aperture,0x101000,1088,27,5,1,2,&other)==0);
    CHECK(bindIntelP96Image(&aperture,0x100040,1087,27,5,1,2,&other)==-1);
    CHECK(bindIntelP96Image(&aperture,0x100041,1088,27,5,1,2,&other)==-1);
    /* Pixel rows fit, but the texture overfetch would reach the reserved engine pages. */
    CHECK(bindIntelP96Image(&aperture,0x101c00,1088,27,5,1,2,&other)==-1);
    CHECK(other.gpu_address==0x901000);

    struct IntelRcsMapping maps[] = {
        {0x1100000,0x260000,16384,false}, {0x1200000,0x270000,4096,false},
        aperture.pixels[0], {0x1300000,0x280000,4096,true}, {0x1400000,0x290000,4096,false},
        {0x1500000,0x400000,8192,true}};
    struct IntelRcsQueue queue={.pinned=true,.enabled=true,.mappings=maps,.mapping_count=6,
        .storage={.cpu=upload},.state_mapping=4,.uncached_mocs=2,.initial_state=INTEL_CONTEXT_SAVED};
    const struct IntelUrbLimits limits={32768,128*1024,64,1856,336,64,2};
    const struct IntelVertexElement colors[]={{0,INTEL_VERTEX_FLOAT4},{16,INTEL_VERTEX_RGBA8_UNORM}};
    struct IntelVertexDraw draw={.address=maps[1].address,.size=60,.count=3,.stride=20,.mocs_index=2,
        .elements=colors,.element_count=2,.x0=3,.x1=21,.y0=0,.y1=2};
    struct IntelOffscreenBatch b={.batch=0,.vertices=1,.target=2,.sync=3,
        .upload={upload,0x500000,0x260000,sizeof(upload)}};

    size_t producer=encodeIntelOffscreenDraw(&queue,&b,&named,&draw,intelRcsColorProgram(),&limits,false);
    CHECK(producer>0 && producer<1024);
    CHECK(word(1024+8)==named.gpu_address && !word(1024+9));
    CHECK(!(word(2048+1)>>31));
    CHECK(word(2048+24)==3 && word(2048+25)==(1U<<16|20));

    uint32_t producer_view[16];
    memcpy(producer_view,upload+1024,sizeof(producer_view));
    const struct IntelLinkedColor program={
        .vs={texture_vs,sizeof(texture_vs),2}, .ps8={texture_ps8,sizeof(texture_ps8),4},
        .ps16={texture_ps16,sizeof(texture_ps16),6}, .vs_read_length=1, .vue_slots=3,
        .first_pair=1,.input_count=1,.barycentric_modes=1,.vector_mask=true,.texture_count=1};
    const struct IntelVertexElement texcoords[]={{0,INTEL_VERTEX_FLOAT4},{16,INTEL_VERTEX_FLOAT2}};
    draw.elements=texcoords;
    draw.size=72;
    draw.stride=24;
    struct IntelTextureBinding input={.image=named,.mapping=2,.levels=1,.aperture=true,
        .sampler={.u=INTEL_TEXTURE_REPEAT,.v=INTEL_TEXTURE_REPEAT}};
    b.textures=&input; b.texture_count=1;
#define SAMPLE() encodeIntelOffscreenDraw(&queue,&b,&other,&draw,&program,&limits,false)
    size_t consumer=SAMPLE();
    CHECK(consumer>0 && consumer<1024);
    CHECK(word(1024+8)==other.gpu_address && word(1056+8)==named.gpu_address);
    for (unsigned i=0;i<16;++i) {
        uint32_t expected=intelGpuWord(producer_view[i]) | (i==0 ? 1U<<28 : 0);
        CHECK(word(1056+i)==expected);
    }
    unsigned flush=0, invalidate=0, primitive=0;
    for (unsigned i=0;i+1<consumer;++i) {
        if (word(i)==0x7a000004 && word(i+1)==0x00105021 && word(i+2)==maps[3].address) flush=i;
        if (word(i)==0x7a000004 && word(i+1)==0x0010440c && word(i+2)==maps[3].address) invalidate=i;
        if (word(i)==0x7b000005) primitive=i;
    }
    CHECK(flush && flush<invalidate && invalidate<primitive);
    memset(upload,0xda,sizeof(upload));
    input.image=other;
    CHECK(!SAMPLE());
    input.mapping=5;
    input.image.gpu_address=maps[5].address+0x1000;
    CHECK(!SAMPLE());
    input.image=named;
    input.mapping=2;
    input.aperture=false;
    CHECK(!SAMPLE());
    input.aperture=true;
    input.levels=2;
    CHECK(!SAMPLE());
    input.levels=1;
    input.mapping=3;
    CHECK(!SAMPLE());
    for (unsigned i=0;i<4096;++i) if(word(i)!=0xdadadada) return 20;
    CHECK(word(1024)==0xdadadada);

    struct IntelP96Aperture large_aperture;
    struct IntelMipLayout large_layout;
    const unsigned mip_levels = 11;
    CHECK(intelMipLayout(1024, 1024, mip_levels, &large_layout));
    CHECK(large_layout.bytes > 4U * 1024 * 1024);
    CHECK(initIntelP96Aperture(&large_aperture, 0x30000000, 0x40000000, 16U * 1024 * 1024,
        0x2000000, 7U * 1024 * 1024, 1U * 1024 * 1024));

    /* Full chain fits after the reserved region, whereas only L0 fits before it. */
    CHECK(bindIntelP96Image(&large_aperture, 0x30800000, large_layout.bytes, 1024, 1024,
        mip_levels, 2, &input.image) == 1);
    CHECK(input.image.allocation_size == large_layout.bytes);
    CHECK(bindIntelP96Image(&large_aperture, 0x30100000, large_layout.bytes, 1024, 1024,
        mip_levels, 2, &input.image) == -1);

    maps[5] = large_aperture.pixels[1];
    input.mapping = 5;
    input.levels = mip_levels;
    CHECK(SAMPLE() > 0);
    CHECK(word(1056 + 8) == input.image.gpu_address);
    CHECK((word(1056 + 5) & 0x0f) == mip_levels - 1);

    struct IntelResourceGeneration program_gen={INTEL_RESOURCE_PROGRAM,1,destroy};
    struct IntelResourceGeneration vertices={INTEL_RESOURCE_VERTICES,1,destroy};
    struct IntelResourceGeneration a={INTEL_RESOURCE_COLOR_IMAGE,1,destroy};
    struct IntelResourceGeneration other_gen={INTEL_RESOURCE_TARGET,1,destroy};
    struct IntelDrawResources refs={.program=&program_gen,.vertices=&vertices,.target=&a};
    struct IntelHeldResources write={0},read={0};
    CHECK(holdIntelDrawResources(&write,&refs) && a.references==2);
    refs.textures[0]=&a; refs.texture_count=1;
    CHECK(!holdIntelDrawResources(&read,&refs) && !read.count && a.references==2);
    refs.target=&other_gen;
    CHECK(holdIntelDrawResources(&read,&refs) && a.references==3);
    dropIntelGeneration(&a);
    releaseIntelDrawResources(&write);
    CHECK(a.references==1 && !destroys);
    releaseIntelDrawResources(&read);
    CHECK(!a.references && destroys==1);
    printf("%u checks passed, two Gen9 draws encoded (%u/%u words), RT flush %u, sampler invalidation %u, primitive %u.\n",
        checks,(unsigned)producer,(unsigned)consumer,flush,invalidate,primitive);
    return 0;
}

int main(void)
{
    return verify();
}
