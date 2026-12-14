/* SPDX-License-Identifier: MPL-2.0 */
#include "render_pipeline.h"
#include "render_memory.h"
#include "depth_state.h"
#include <stdio.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { printf("Gen9 pipeline failed at line %d\n", __LINE__); return 0; } } while (0)

static uint32_t* findStage(uint32_t* words, size_t count, unsigned opcode)
{
    size_t i = 0;
    while (i < count) {
        uint32_t h = intelGpuWord(words[i]);
        size_t length = (h & 255) + 2;
        if (length > count - i) {
            break;
        }
        if (h >> 16 == opcode) {
            return words + i;
        }
        i += length;
    }
    return NULL;
}

int testIntelColorPipeline(void)
{
    /* Byte-order and placement sentinels. These are never executed. */
    _Alignas(4) const uint8_t vertex_bytes[73] = {0,0x61,0xab,0xce};
    const uint8_t* vertex = vertex_bytes + 1;
    const size_t vertex_size = sizeof(vertex_bytes) - 1;
    const uint8_t pixel8[8] = {0x5c,0x21,0xee};
    const uint8_t pixel16[16] = {0x03,0xb7,0x12};
    struct IntelLinkedColor p = {
        .vs={vertex,vertex_size,2}, .ps8={pixel8,sizeof(pixel8),4}, .ps16={pixel16,sizeof(pixel16),6},
        .vs_read_length=1,.vue_slots=5,.first_pair=1,.input_count=2,.source={2,0},
        .flat_inputs=2,.barycentric_modes=1,.kills_pixel=true,.vector_mask=true,.source_w=true
    };
    struct IntelUrbLimits limits = {
        .start=32768,.size=128*1024,.min_entries=64,.max_entries=1856,.vs_threads=336,
        .ps_threads_per_psd=64,.mocs_index=2
    };

    size_t bytes = 7, count = 11;
    _Alignas(4) uint32_t storage[66];
    uint32_t batch[136];
    memset(storage, 0x7d, sizeof(storage));
    memset(batch, 0x7d, sizeof(batch));
    uint8_t* heap = (uint8_t*)(storage + 1);
    uint32_t* words = batch + 1;
    const uint64_t base = UINT64_C(0xffffffc0);
#define BUILD(cap, n) buildIntelColorPipeline(&p, &limits, base, storage + 1, cap, words, n, &bytes, &count)
    CHECK(!BUILD(255, 134) && !BUILD(256, 133));
    p.source[1] = 3;
    CHECK(!BUILD(256,134));
    p.source[1] = 0;
    limits.size = 4096;
    CHECK(!BUILD(256,134));
    limits.size = 128*1024;
    for (size_t i = 0; i < sizeof(storage) / sizeof(*storage); ++i) CHECK(storage[i] == 0x7d7d7d7d);
    for (unsigned i = 0; i < 136; ++i) CHECK(batch[i] == 0x7d7d7d7d);
    CHECK(bytes == 7 && count == 11);

    CHECK(BUILD(256,134) && bytes == 256 && count == 134);
    CHECK(storage[0] == 0x7d7d7d7d && storage[65] == 0x7d7d7d7d);
    CHECK(batch[0] == 0x7d7d7d7d && batch[135] == 0x7d7d7d7d);
    CHECK(!memcmp(heap,vertex,vertex_size) && !memcmp(heap+128,pixel8,sizeof(pixel8)) &&
        !memcmp(heap+192,pixel16,sizeof(pixel16)) && heap[72] == 0 && heap[255] == 0);
    uint32_t* urb = findStage(words,count,0x7830);
    uint32_t* vs = findStage(words,count,0x7810);
    uint32_t* ps = findStage(words,count,0x7820);
    uint32_t* psx = findStage(words,count,0x784f);
    uint32_t* sbe = findStage(words,count,0x781f);
    uint32_t* swiz = findStage(words,count,0x7851);
    CHECK(urb && vs && ps && psx && sbe && swiz);
    CHECK(intelGpuWord(urb[1]) == 0x08010400 && intelGpuWord(vs[1]) == 0xffffffc0);
    CHECK(intelGpuWord(ps[1]) == 0x40 && intelGpuWord(ps[2]) == 1 &&
        intelGpuWord(ps[10]) == 0x80 && intelGpuWord(ps[11]) == 1 &&
        intelGpuWord(ps[7]) == 0x40006 && intelGpuWord(ps[6]) == 0x1f800003);
    CHECK(intelGpuWord(findStage(words,count,0x7814)[1]) == 0x80100844);
    CHECK(intelGpuWord(psx[1]) == 0x90800100 && intelGpuWord(swiz[1]) == 2 &&
        intelGpuWord(sbe[1]) == 0x30b01020 && intelGpuWord(sbe[3]) == 2);

    uint32_t* raster = findStage(words, count, 0x7850);
    CHECK(raster && intelGpuWord(raster[1]) == 0x04010003 && !raster[2] && !raster[3] && !raster[4]);

    const struct IntelRasterOptions bias = {
        .color_mask = 15, .depth_bias = true, .depth_offset_constant = -2.0f, .depth_offset_scale = 1.5f
    };
    CHECK(buildIntelRasterPipeline(&p, &limits, base, storage + 1, 256, words, 134, &bytes, &count, &bias, 0, true));
    CHECK(intelGpuWord(raster[1]) == 0x04010203 && intelGpuWord(raster[2]) == 0xc0000000 &&
        intelGpuWord(raster[3]) == 0x3fc00000 && !raster[4]);

    CHECK(BUILD(256, 134) && intelGpuWord(raster[1]) == 0x04010003 && !raster[2] && !raster[3] && !raster[4]);

    p.ps8 = (struct IntelEuKernel){0};
    p.first_pair = p.input_count = p.flat_inputs = p.barycentric_modes = 0;
    p.kills_pixel = p.vector_mask = p.source_w = false;
    CHECK(BUILD(256,134) && bytes == 192 && count == 134);
    CHECK(intelGpuWord(ps[6]) == 0x1f800002 && intelGpuWord(ps[7]) == 0x60000 &&
        intelGpuWord(ps[3]) == 0x40000 && intelGpuWord(psx[1]) == 0x80000000);
    /* Six VF attributes need two rows even if VS writes just header and
     * position. Each row is 64 bytes; 128 KiB holds 1024 such entries. */
    p.vue_slots = 2;
    p.vertex_element_count = 6;
    CHECK(BUILD(256,134));
    CHECK(intelGpuWord(urb[1]) == 0x08010400);
    p.vertex_element_count = 0;
    p.vs_read_offset = 2;
    p.vs_read_length = 1;
    CHECK(BUILD(256,134));
    CHECK(intelGpuWord(urb[1]) == 0x08010400);
    p.vs_read_offset = 0;
    CHECK(BUILD(256,134));
    CHECK(intelGpuWord(urb[1]) == 0x08000740);
    puts("URB input/output allocation limits passed");
    p.ps16 = (struct IntelEuKernel){0};
    CHECK(!BUILD(256,134));
    puts("Gen9 linked VS/PS layout, native dispatch, VUE, bounds and rejected-state guards passed");
    return 1;
}
