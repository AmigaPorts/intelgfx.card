/* SPDX-License-Identifier: MPL-2.0 */
#include "render_surface.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { printf("Failed at line %d\n", __LINE__); return 20; } } while (0)

/* Independent RENDER_SURFACE_STATE output from Mesa ISL for Kaby Lake GT2,
 * linear B8G8R8A8_UNORM, 1920x1080, 7680-byte rows and MOCS index 2. */
static const uint8_t expected[64] = {
    0x00, 0x40, 0x01, 0x23, 0x0e, 0x01, 0x00, 0x04,
    0x7f, 0x07, 0x37, 0x04, 0xff, 0x1d, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x77, 0x09,
    0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
};

int main(void)
{
    struct IntelRenderSurface base = {0x100000, 7680 * 1080, 1920, 1080, 7680, INTEL_RENDER_BGRA8, 2};
    struct IntelRenderSurface test;
    uint8_t guarded[66];
    uint8_t* result = guarded + 1;

    memset(guarded, 0xad, sizeof(guarded));
    CHECK(encodeIntelRenderSurface(&base, result));
    CHECK(!memcmp(result, expected, sizeof(expected)));
    CHECK(guarded[0] == 0xad && guarded[65] == 0xad);

    test = base;
    test.format = INTEL_RENDER_RGB565;
    test.pitch = 3840;
    CHECK(encodeIntelRenderSurface(&test, result));
    CHECK(result[3] == 0x24 && result[12] == 0xff && result[13] == 0x0e);

    test.format = INTEL_RENDER_RGBA8;
    test.gpu_address = UINT64_C(0x1fffffff0);
    test.width = 5;
    test.height = 3;
    test.pitch = 24;
    test.allocation_size = 72;
    CHECK(encodeIntelRenderSurface(&test, result));
    CHECK(result[2] == 0x1d && result[3] == 0x23 && result[4] == 1);
    CHECK(result[8] == 4 && result[10] == 2 && result[12] == 23);
    CHECK(result[32] == 0xf0 && result[35] == 0xff && result[36] == 1);

    test = base;
    test.width = test.height = 16384;
    test.pitch = 1U << 18;
    test.allocation_size = (uint64_t)test.pitch * test.height;
    test.gpu_address = (UINT64_C(1) << 47) - test.allocation_size;
    test.mocs_index = 63;
    CHECK(encodeIntelRenderSurface(&test, result));
    CHECK(result[7] == 0x7e && result[9] == 0x3f && result[11] == 0x3f && result[14] == 3);

    memset(result, 0xcc, 64);
    test.gpu_address += 4;
    CHECK(!encodeIntelRenderSurface(&test, result));

    struct IntelRenderSurface bad[] = {
        {0, 4, 0, 1, 4, INTEL_RENDER_BGRA8, 1},
        {0, 4, 1, 0, 4, INTEL_RENDER_BGRA8, 1},
        {0, UINT64_MAX, 16385, 1, 65540, INTEL_RENDER_RGBA8, 1},
        {0, UINT64_MAX, 1, 16385, 4, INTEL_RENDER_RGBA8, 1},
        {0, UINT64_MAX, 1, 1, 262148, INTEL_RENDER_RGBA8, 1},
        {0, 8, 3, 1, 8, INTEL_RENDER_RGBA8, 1},
        {0, 6, 1, 1, 6, INTEL_RENDER_RGBA8, 1},
        {1, 4, 1, 1, 4, INTEL_RENDER_RGBA8, 1},
        {0, 71, 5, 3, 24, INTEL_RENDER_RGBA8, 1},
        {UINT64_MAX - 3, 4, 1, 1, 4, INTEL_RENDER_RGBA8, 1},
        {0, 4, 1, 1, 4, (enum IntelRenderFormat)99, 1},
        {0, 4, 1, 1, 4, INTEL_RENDER_RGBA8, 0},
        {0, 4, 1, 1, 4, INTEL_RENDER_RGBA8, 64},
    };

    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        CHECK(!encodeIntelRenderSurface(&bad[i], result));
    }
    CHECK(!encodeIntelRenderSurface(NULL, result));
    CHECK(!encodeIntelRenderSurface(&base, NULL));
    for (unsigned i = 0; i < 64; ++i) {
        CHECK(result[i] == 0xcc);
    }
    CHECK(guarded[0] == 0xad && guarded[65] == 0xad);
    puts("Gen9 surface byte order, formats, limits and allocation guards passed");
    return 0;
}
