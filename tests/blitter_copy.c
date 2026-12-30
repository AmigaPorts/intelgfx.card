/* SPDX-License-Identifier: MPL-2.0 */
#include "blitter_copy.h"
#include "render_memory.h"
#include <stdio.h>
#include <string.h>

#define CHECK(v) do { if (!(v)) { printf("Failed at line %d\n", __LINE__); return false; } } while (0)
enum { PAGE = 4096, BYTES = 6 * PAGE };
static const struct IntelRcsMapping maps[] = {
    {0xfffff000ULL, 0x2000000, 2 * PAGE, true}, {0x100008000ULL, 0x2002000, PAGE, true},
    {0x100010000ULL, 0x2003000, 2 * PAGE, true}, {0x100020000ULL, 0x2000000, 2 * PAGE, true}
};
static uint8_t video[BYTES], visible[BYTES], expected[BYTES];

static size_t indexOf(uint64_t va)
{
    for (unsigned i = 0; i < 4; ++i) {
        if (va >= maps[i].address && va - maps[i].address < maps[i].bytes) {
            return maps[i].physical - maps[0].physical + (size_t)(va - maps[i].address);
        }
    }
    return BYTES;
}

static uint64_t address(const uint32_t* p)
{
    return (uint64_t)intelGpuWord(p[1]) << 32 | intelGpuWord(p[0]);
}

static bool rowsOverlap(size_t src, unsigned sp, size_t dst, unsigned dp, unsigned rows, unsigned bytes)
{
    for (unsigned i = 0; i < rows; ++i) {
        size_t in = src + i * sp;
        for (unsigned j = 0; j < rows; ++j) {
            size_t out = dst + j * dp;
            if (in < out + bytes && out < in + bytes) {
                return true;
            }
        }
    }
    return false;
}

/* The model keeps preceding writes invisible to later source reads until
 * MI_FLUSH_DW. Only a common GPU base with matching pitch allows directional
 * traversal. Other overlapping views must go through the scratch surface. */
static bool execute(const uint32_t* p, size_t count)
{
    size_t i = 0;
    while (i < count) {
        uint32_t opcode = intelGpuWord(p[i]);
        if (opcode == 0x05000000) {
            return i + 1 == count;
        }
        if (opcode == 0x13000003) {
            CHECK(count - i > 5 && !p[i+1] && !p[i+2] && !p[i+3] && !p[i+4]);
            memcpy(visible, video, BYTES);
            i += 5;
            continue;
        }
        if ((opcode & ~0x00300000U) == 0x54000005) {
            CHECK(count - i > 7);
            uint32_t control = intelGpuWord(p[i+1]);
            unsigned depth = control >> 24;
            CHECK(depth == 0 || depth == 1 || depth == 3);
            unsigned cpp = depth == 3 ? 4 : depth + 1;
            unsigned rop = (control >> 16) & 255;
            CHECK(rop == 0xf0 || rop == 0x55);
            CHECK(opcode == (cpp != 4 ? 0x54000005U : rop == 0x55 ? 0x54100005U : 0x54300005U));

            unsigned pitch = control & 65535;
            unsigned first = intelGpuWord(p[i+2]), last = intelGpuWord(p[i+3]);
            unsigned width = (last & 65535) - (first & 65535);
            unsigned height = (last >> 16) - (first >> 16);
            uint32_t color = intelGpuWord(p[i+6]);
            size_t dst = indexOf(address(p+i+4)) + (first >> 16) * pitch + (first & 65535) * cpp;
            CHECK(width && height && dst + (height - 1) * pitch + width * cpp <= BYTES);

            for (unsigned row = 0; row < height; ++row) {
                for (unsigned pixel = 0; pixel < width; ++pixel) {
                    for (unsigned byte = 0; byte < cpp; ++byte) {
                        size_t at = dst + row * pitch + pixel * cpp + byte;
                        if (byte == 3 && !(opcode & (1U << 21))) {
                            continue;
                        }
                        if (rop == 0x55) {
                            video[at] ^= 0xff;
                        } else {
                            video[at] = color >> (byte * 8);
                        }
                    }
                }
            }
            i += 7;
            continue;
        }
        CHECK(count - i > 10);
        uint32_t control = intelGpuWord(p[i+1]);
        unsigned depth = control >> 24;
        CHECK(depth == 0 || depth == 1 || depth == 3);
        unsigned cpp = depth == 3 ? 4 : depth + 1;
        CHECK(opcode == (cpp == 4 ? 0x54f00008U : 0x54c00008U));
        CHECK((control & 0x00ff0000U) == 0x00cc0000U);
        unsigned dp = control & 65535, sp = intelGpuWord(p[i+7]);
        unsigned d0 = intelGpuWord(p[i+2]), d1 = intelGpuWord(p[i+3]), s0 = intelGpuWord(p[i+6]);
        unsigned w = (d1 & 65535) - (d0 & 65535), h = (d1 >> 16) - (d0 >> 16);
        size_t src = indexOf(address(p+i+8)) + (s0 >> 16) * sp + (s0 & 65535) * cpp;
        size_t dst = indexOf(address(p+i+4)) + (d0 >> 16) * dp + (d0 & 65535) * cpp;
        CHECK(w && h && w < 40 && h < 30);
        CHECK(src + (h-1)*sp + w*cpp <= BYTES && dst + (h-1)*dp + w*cpp <= BYTES);
        if (rowsOverlap(src, sp, dst, dp, h, w * cpp)) {
            CHECK(address(p+i+8) == address(p+i+4) && sp == dp);
            CHECK(((s0 & 65535) + w) * cpp <= sp && (d1 & 65535) * cpp <= dp);

            for (unsigned n = 0; n < h; ++n) {
                unsigned row = (s0 >> 16) < (d0 >> 16) ? h - 1 - n : n;
                memmove(video + dst + row * dp, video + src + row * sp, w * cpp);
            }
        } else {
            for (unsigned row = 0; row < h; ++row) {
                memcpy(video + dst + row * dp, visible + src + row * sp, w * cpp);
            }
        }
        i += 10;
    }
    return false;
}

static bool sample(unsigned cpp, unsigned direction, unsigned layout)
{
    struct IntelBltSurface src = {0, 64, 128, 27, 21};
    struct IntelBltSurface dst = src;
    unsigned x = 5, y = 5;
    struct IntelBltRect rect = {6, 6, 13, 9};
    x += direction % 3;
    y += direction / 3;
    if (layout == 1) {
        dst.mapping = 1;
    } else if (layout == 2) {
        dst.mapping = 3; /* A second GPU VA aliases the first surface's physical pages. */
        dst.offset = 128;
        dst.pitch = 132;
    } else if (layout == 3) {
        dst.offset = PAGE; /* Disjoint views of one P96 allocation, across 4 GiB. */
    } else if (layout == 7) {
        /* Picasso96 can place both bitmap starts inside a GPU cache line. */
        src.offset += 3 * cpp;
        dst.offset += 5 * cpp;
    } else if (layout == 8) {
        dst.pitch = 132; /* Equal bases but incompatible row grids. */
    } else if (layout == 9) {
        dst.mapping = 3; /* Equal pitches but different GPU aliases. */
    } else if (layout == 10) {
        src.offset += 60;
        dst.offset += 60;
        src.pitch = dst.pitch = 28 * cpp;
    } else if (layout == 11 || layout == 12) {
        /* Two clipped views of the same bitmap, with a different first row. */
        src.offset += 3 * cpp;
        dst.offset += 5 * cpp;
        if (layout == 11) {
            src.offset += 2 * src.pitch;
        } else {
            dst.offset += 2 * dst.pitch;
        }
    } else if (layout == 13) {
        /* Cache-line displacement that cannot be expressed as a whole row. */
        dst.offset += 64;
    } else if (layout >= 4) {
        rect.x = 2;
        rect.width = 4;
        x = 23; /* Disjoint columns, including views with different bases. */
        if (layout >= 5) {
            dst.mapping = 3;
            dst.offset = 128;
        }
        if (layout == 6) {
            x = 16; /* At 32 bpp a destination row crosses the next source row. */
        }
    }
    for (unsigned i = 0; i < BYTES; ++i) {
        video[i] = (uint8_t)((i * 13 + (i >> 7) * 11) ^ (i >> 8));
    }
    memcpy(expected, video, BYTES);
    memcpy(visible, video, BYTES);

    size_t s = maps[src.mapping].physical - maps[0].physical + src.offset + rect.y*src.pitch + rect.x*cpp;
    size_t d = maps[dst.mapping].physical - maps[0].physical + dst.offset + y*dst.pitch + x*cpp;
    bool shared_grid = layout == 0 || layout == 7 || layout == 11 || layout == 12;
    bool stage = layout == 2 || layout == 8 ||
        (!shared_grid && rowsOverlap(s, src.pitch, d, dst.pitch, rect.height, rect.width * cpp));
    for (unsigned row = 0; row < rect.height; ++row) {
        const uint8_t* input = visible + s + row*src.pitch;
        memcpy(expected + d + row*dst.pitch, input, rect.width*cpp);
        if (stage) {
            memcpy(expected + 3*PAGE + row*64, input, rect.width*cpp);
        }
    }

    _Alignas(4) uint32_t packet[28];
    memset(packet, 0x37, sizeof(packet));
    size_t words = encodeIntelBcsCopy(maps, 4, &src, &dst, rect, x, y, cpp, 2, packet+1, 26);
    CHECK(words == (stage ? 26U : 11U));
    CHECK(execute(packet+1, words) && !memcmp(video, expected, BYTES));
    CHECK(packet[0] == 0x37373737 && packet[words + 1] == 0x37373737);
    return true;
}

static bool rejected(void)
{
    struct IntelBltSurface s = {0, 64, 128, 27, 21};
    struct IntelBltSurface d = s;
    d.mapping = 3; /* Force the scratch path through a second VA. */
    struct IntelBltRect r = {6, 6, 13, 9};
    _Alignas(4) uint32_t words[27];
    memset(words, 0x37, sizeof(words));
#define COPY() encodeIntelBcsCopy(maps, 4, &s, &d, r, 2, 1, 4, 2, words, 26)
    CHECK(!encodeIntelBcsCopy(maps, 4, &s, &d, r, 2, 1, 4, 3, words, 26)); /* aliased scratch */
    CHECK(!encodeIntelBcsCopy(maps, 4, &s, &d, r, 2, 1, 4, 2, words, 25));
    CHECK(!encodeIntelBcsCopy(maps, 4, &s, &d, r, UINT32_MAX, 1, 4, 2, words, 26));
    CHECK(!encodeIntelBcsCopy(maps, 4, &s, &d, r, 2, 1, 3, 2, words, 26));
    struct IntelRcsMapping readonly[4];
    memcpy(readonly, maps, sizeof(readonly));
    readonly[d.mapping].writable = false;
    CHECK(!encodeIntelBcsCopy(readonly, 4, &s, &d, r, 2, 1, 4, 2, words, 26));
    s.pitch = 0x8000;
    CHECK(!COPY());
    s.pitch = 128;
    s.offset = 2;  /* Not aligned to a 32-bit pixel. */
    CHECK(!COPY());
    s.offset = 8192;
    CHECK(!COPY());
    s.offset = 64;
    r.height = 0;
    CHECK(!COPY());
    r.height = 0xfffffffeU;
    CHECK(!COPY());
    for (unsigned i = 0; i < 27; ++i) {
        CHECK(words[i] == 0x37373737U);
    }

    struct IntelRcsRegion page = {words, 0xfffff000, 0x2000000, 4096};
    CHECK(!encodeIntelBcsFence(&page, 32, 1, words, 5)); /* KBL address-bit-5 erratum. */
    CHECK(!encodeIntelBcsFence(&page, 4096, 1, words, 5));
    CHECK(!encodeIntelBcsFence(&page, 1, 1, words, 5));
    CHECK(!encodeIntelBcsFence(&page, 0, 0, words, 5));
    CHECK(!encodeIntelBcsFence(&page, 0, 1, words, 4));
    for (unsigned i = 0; i < 27; ++i) {
        CHECK(words[i] == 0x37373737U);
    }
    CHECK(encodeIntelBcsFence(&page, 64, 0x99a37e56, words, 5) == 5);
    CHECK(intelGpuWord(words[0]) == 0x13004003 && intelGpuWord(words[1]) == 0xfffff044);
    CHECK(!words[2] && intelGpuWord(words[3]) == 0x99a37e56 && intelGpuWord(words[4]) == 0x665c81a9);
    CHECK(words[5] == 0x37373737U);
    return true;
}

static bool nearLastRow(void)
{
    const struct IntelRcsMapping ranges[] = {
        {0x100000, 0x800000, 0x400000, true},
        {0x500000, 0xc00000, PAGE, true}
    };
    struct IntelBltSurface source = {0, 128, 128, 32, 32767};
    struct IntelBltSurface dest = {0, 0, 128, 32, 32767};
    struct IntelBltRect rect = {0, 32765, 16, 2};
    _Alignas(4) uint32_t words[26];

    // Both rectangles fit, but shifting the source down one row would
    // put its exclusive bottom at 32768 in the hardware coordinate space.
    CHECK(encodeIntelBcsCopy(ranges, 2, &source, &dest, rect, 0, rect.y, 4, 1, words, 26) == 26);

    --rect.y;
    CHECK(encodeIntelBcsCopy(ranges, 2, &source, &dest, rect, 0, rect.y, 4, 1, words, 26) == 11);
    CHECK((intelGpuWord(words[6]) >> 16) == rect.y + 1);
    return true;
}

static bool colorBlt(unsigned cpp, unsigned mapping, unsigned leading, enum IntelBltColorOp op)
{
    struct IntelBltSurface dst = {mapping, 64 + leading * cpp, 128, 24, 21};
    struct IntelBltRect rect = {3, 5, 17, 11};
    uint32_t color = 0x7b29c56e;
    for (unsigned i = 0; i < BYTES; ++i) {
        video[i] = (uint8_t)(i * 193u + (i >> 7));
    }
    memcpy(expected, video, BYTES);

    size_t dst_byte = maps[mapping].physical - maps[0].physical + dst.offset;
    for (unsigned row = rect.y; row < rect.y + rect.height; ++row) {
        for (unsigned x = rect.x; x < rect.x + rect.width; ++x) {
            for (unsigned byte = 0; byte < cpp; ++byte) {
                size_t at = dst_byte + row * dst.pitch + x * cpp + byte;
                if (op == INTEL_BLT_FILL) {
                    expected[at] = color >> (byte * 8);
                } else if (byte < 3) {
                    expected[at] ^= 0xff;
                }
            }
        }
    }

    _Alignas(4) uint32_t words[10];
    memset(words, 0x37, sizeof(words));
    CHECK(encodeIntelBcsColor(maps, 4, &dst, rect, cpp, op, color, words + 1, 8) == 8);
    CHECK(execute(words + 1, 8) && !memcmp(video, expected, BYTES));
    CHECK(words[0] == 0x37373737 && words[9] == 0x37373737);

    memset(words, 0x37, sizeof(words));
    CHECK(!encodeIntelBcsColor(maps, 4, &dst, rect, cpp, (enum IntelBltColorOp)99, color, words + 1, 8));
    CHECK(!encodeIntelBcsColor(maps, 4, &dst, rect, cpp, op, color, words + 1, 7));
    rect.width = dst.width;
    CHECK(!encodeIntelBcsColor(maps, 4, &dst, rect, cpp, op, color, words + 1, 8));
    rect.width = 17;
    rect.height = UINT32_MAX;
    CHECK(!encodeIntelBcsColor(maps, 4, &dst, rect, cpp, op, color, words + 1, 8));
    for (unsigned i = 0; i < 10; ++i) {
        CHECK(words[i] == 0x37373737);
    }
    return true;
}

int main(void)
{
    for (unsigned cpp = 1; cpp <= 4; cpp *= 2) {
        for (unsigned mapping = 0; mapping < 4; ++mapping) {
            for (unsigned leading = 0; leading < 4; ++leading) {
                if (!colorBlt(cpp, mapping, leading, INTEL_BLT_FILL) ||
                    !colorBlt(cpp, mapping, leading, INTEL_BLT_INVERT)) {
                    return 20;
                }
            }
        }
        for (unsigned layout = 0; layout < 14; ++layout) {
            for (unsigned direction = 0; direction < 9; ++direction) {
                if (!sample(cpp, direction, layout)) {
                    return 20;
                }
            }
        }
    }
    if (!rejected() || !nearLastRow()) {
        return 20;
    }
    puts("378 guarded BCS copies: 8/16/32bpp, overlap directions, mixed pitches, physical aliases,");
    puts("disjoint columns, displaced views, scratch flush visibility, invalid bounds and GGTT fences.");
    puts("48 guarded BCS inversions passed, including 32-bit alpha preservation.");
    puts("48 guarded BCS solid fills: native colors, 8/16/32bpp, high addresses and displaced views.");
    return 0;
}
