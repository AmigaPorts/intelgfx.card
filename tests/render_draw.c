/* SPDX-License-Identifier: MPL-2.0 */
#include "render_draw.h"
#include "render_target.h"
#include "render_memory.h"
#include <stdio.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { printf("Gen9 draw failed at line %d\n", __LINE__); return 0; } } while (0)

int testIntelVertexDraw(void)
{
    struct IntelVertexElement attr[] = {{0, INTEL_VERTEX_FLOAT4}, {16, INTEL_VERTEX_RGBA8_UNORM}};
    struct IntelVertexDraw d = {
        .address = UINT64_C(0xfffffff8), .size = 100, .first = 2, .count = 3, .stride = 20,
        .mocs_index = 2, .primitive = INTEL_DRAW_TRIANGLES, .elements = attr, .element_count = 2,
        .x0 = 3, .y0 = 4, .x1 = 34, .y1 = 26
    };
    uint32_t words[37];
    memset(words, 0x7d, sizeof(words));

    CHECK(!encodeIntelVertexDraw(&d, words + 1, 32));
    d.size = 99;
    CHECK(!encodeIntelVertexDraw(&d, words + 1, 33));
    d.size = 100;
    attr[1].format = (enum IntelVertexFormat)-1;
    CHECK(!encodeIntelVertexDraw(&d, words + 1, 33));
    attr[1].format = INTEL_VERTEX_RGBA8_UNORM;
    d.first = UINT32_MAX;
    CHECK(!encodeIntelVertexDraw(&d, words + 1, 33));
    d.first = 2;
    d.y1 = d.y0;
    CHECK(!encodeIntelVertexDraw(&d, words + 1, 33));
    d.y1 = 26;
    d.address = (UINT64_C(1) << 47) - 96;
    CHECK(!encodeIntelVertexDraw(&d, words + 1, 33));

    for (unsigned i = 0; i < 37; ++i) {
        CHECK(words[i] == 0x7d7d7d7d);
    }
    d.address = UINT64_C(0xfffffff8);
    CHECK(encodeIntelVertexDraw(&d, words + 1, 33) == 33);
    uint32_t expected[] = {
        0x79000002,0x00040003,0x00190021,0,
        0x784b0000,4,0x78080003,0x00044014,0xfffffff8,0,100,
        0x78090003,0x02000000,0x11110000,0x02c70010,0x11110000,
        0x78490001,0,0,0x78490001,1,0,0x784a0000,0,0x780c0000,0,
        0x7b000005,0,3,2,1,0,0
    };
    for (unsigned i = 0; i < 33; ++i) {
        CHECK(intelGpuWord(words[i + 1]) == expected[i]);
    }
    CHECK(words[0] == 0x7d7d7d7d && words[34] == 0x7d7d7d7d);

    d.primitive = INTEL_DRAW_RECTANGLES;
    d.element_count = 1;
    attr[0].format = INTEL_VERTEX_FLOAT3;
    CHECK(encodeIntelVertexDraw(&d, words, 33) == 28 && intelGpuWord(words[5]) == 15 &&
        intelGpuWord(words[13]) == 0x11130000);
    struct IntelRenderSurface color = {
        .gpu_address = UINT64_C(0x108000100), .allocation_size = 192 * 29,
        .width = 37, .height = 29, .pitch = 192, .format = INTEL_RENDER_RGBA8, .mocs_index = 2
    };
    struct IntelOffscreenState state, original;
    memset(&state, 0x7d, sizeof(state));
    original = state;
    CHECK(!encodeIntelOffscreenTarget(&color, 3, 3, 31, 23, false, 0xffc0, 0, &state));
    CHECK(!encodeIntelOffscreenTarget(&color, 3, 3, 31, 23, false, 0x100, 0xffffffc0, &state));
    CHECK(!encodeIntelOffscreenTarget(&color, 3, 3, UINT32_MAX, 23, false, 64, 0, &state));
    CHECK(!memcmp(&state, &original, sizeof(state)));
    CHECK(encodeIntelOffscreenTarget(&color, 3, 3, 31, 23, true, 0xff80, 0x300, &state));
    CHECK(intelGpuWord(state.commands[1]) == 0xffc0 && intelGpuWord(state.surface[16]) == 0xff80);
    CHECK(intelGpuWord(state.surface[8]) == 0x08000100 && intelGpuWord(state.surface[9]) == 1);
    CHECK(intelGpuWord(state.dynamic[0]) == 0x41940000 && intelGpuWord(state.dynamic[1]) == 0xc1680000);
    CHECK(intelGpuWord(state.dynamic[24]) == 0x00030003 && intelGpuWord(state.dynamic[25]) == 0x00190021);
    puts("Gen9 offscreen binding, viewport, triangle/rectangle draw blocks and bounds passed");
    return 1;
}
