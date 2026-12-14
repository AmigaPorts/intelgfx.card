/* SPDX-License-Identifier: MPL-2.0 */
#include "render_batch.h"
#include "render_fill.h"
#include "render_context.h"
#include "render_memory.h"
#include "render_stream.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            printf("Gen9 batch failed at line %d\n", __LINE__);                                                        \
            return 0;                                                                                                  \
        }                                                                                                              \
    } while (0)

static uint32_t upload[4096 + 2], control[INTEL_RCS_QUEUE_BYTES / 4], tables[8 * 1024];
static const struct IntelRcsRegion control_region = {control, 0x300000, 0x1300000, sizeof(control)};
static const struct IntelRcsRegion table_region = {tables, 0x400000, 0x1400000, sizeof(tables)};
static uint32_t state_page[1026];
static const uint32_t guard = 0xc3c3c3c3;

struct SubmitTrace {
    unsigned writes, acknowledged;
    uint32_t gt, render, partition, l3, outer[2], caps, limits, request, actual;
    unsigned frequency_writes;
    bool retired;
};

static uint32_t readReg(void* data, uint32_t reg)
{
    const struct SubmitTrace* trace = data;
    switch (reg) {
        case 0x0d84: return trace->render;
        case 0x130044: return trace->gt;
        case 0x7034: return trace->partition;
        case 0xb024: return trace->l3;
        case 0xc808: return trace->gt ? trace->outer[0] : UINT32_MAX;
        case 0xc80c: return trace->gt ? trace->outer[1] : UINT32_MAX;
        case 0x145998: return trace->gt ? trace->caps : UINT32_MAX;
        case 0x145994: return trace->gt ? trace->limits : UINT32_MAX;
        case 0xa008: return trace->gt ? trace->request : UINT32_MAX;
        case 0xa01c: return trace->gt ? trace->actual : UINT32_MAX;
        case 0x229c:
            return 0x8000;
        case 0x2080:
            return control_region.ggtt + INTEL_RCS_HWS_OFFSET;
        case 0x2234:
            return 1;
        case 0x23a0:
            if (trace->retired) {
                return trace->acknowledged % 6;
            }
            return trace->acknowledged ? ((trace->acknowledged - 1) % 6) * 0x101 : 7;
        case 0x2380: case 0x2388: case 0x2390: case 0x2398:
        case 0x2378:
        case 0x2370:
            return trace->retired ? 0x18 : 0;
        case 0x2384: case 0x238c: case 0x2394: case 0x239c:
        case 0x237c:
        case 0x2374:
            return 0x345;
        default:
            return UINT32_MAX;
    }
}

static void writeReg(void* data, uint32_t reg, uint32_t value)
{
    struct SubmitTrace* trace = data;
    if (reg == 0xa188) {
        trace->gt = value & 1;
    } else if (reg == 0xa278) {
        trace->render = value & 1;
    } else if (reg == 0xa008 && trace->gt && trace->render) {
        trace->request = value;
        ++trace->frequency_writes;
    } else if (reg == 0x2230) {
        ++((struct SubmitTrace*)data)->writes;
    } else if (reg == 0x23a0) {
        ++((struct SubmitTrace*)data)->acknowledged;
        ((struct SubmitTrace*)data)->retired = false;
    }
}

static uint64_t address(const uint32_t* words)
{
    return (uint64_t)intelGpuWord(words[1]) << 32 | intelGpuWord(words[0]);
}

/* Interpret only the privileged restore instructions accepted in this test.
 * Two distinct incoming cache-register values must survive repeated switches.
 * Every store is checked against its owned scratch address. */
static int checkRestore(const uint32_t* words, uint32_t base, uint32_t incoming)
{
    uint32_t sqc = incoming, saved = 0, events = 0;
    bool arbitration = true;
    unsigned coherency = 0, bytes = 0;
    while (bytes < 48) {
        uint32_t op = intelGpuWord(words[bytes++]);
        if (!op) {
            continue;
        }
        if (op == 0x04000000 || op == 0x04000001) {
            CHECK(arbitration != (bool)(op & 1));
            arbitration = op & 1;
            continue;
        }
        CHECK(!arbitration);
        if (op == 0x12400002 || op == 0x14c00002) {
            CHECK(bytes + 3 <= 48 && intelGpuWord(words[bytes]) == 0xb118 && address(words + bytes + 1) == base + 64);
            if (op == 0x12400002) {
                CHECK(!coherency++);
                saved = sqc;
            } else {
                CHECK(coherency++ == 3);
                sqc = saved;
            }
            bytes += 3;
        } else if (op >> 23 == 0x22) {
            unsigned payload = (op & 255) + 1;
            CHECK(bytes + payload <= 48 && !(payload & 1));
            while (payload) {
                uint32_t reg = intelGpuWord(words[bytes++]);
                uint32_t value = intelGpuWord(words[bytes++]);
                if (reg == 0xb118) {
                    CHECK(coherency++ == 1 && (value & (1U << 21)));
                    sqc = value;
                } else if (reg == 0x7014) {
                    CHECK(coherency == 4 && value == 0x10000000);
                    events |= 1;
                } else if (reg == 0x2088) {
                    CHECK(coherency == 4 && value == 0x00020002);
                    events |= 2;
                } else {
                    CHECK(coherency == 4 && reg == 0x2090 && value == 0x10001000);
                    events |= 4;
                }
                payload -= 2;
            }
        } else {
            CHECK(op == 0x7a000004 && bytes + 5 <= 48);
            uint32_t flush = intelGpuWord(words[bytes]);
            if (flush == 0x00100020) {
                CHECK(coherency++ == 2 && (sqc & (1U << 21)));
                CHECK(!address(words + bytes + 1));
            } else {
                CHECK(coherency == 4 && flush == 0x09104000);
                CHECK(address(words + bytes + 1) == base + 128 && !address(words + bytes + 3));
                events |= 8;
            }
            bytes += 5;
        }
    }

    return arbitration && sqc == incoming && coherency == 4 && events == 15;
}

int checkIntelOffscreenProgram(const struct IntelLinkedColor* program)
{
    const struct IntelUrbLimits limits = {.start = 32768,
        .size = 128 * 1024,
        .min_entries = 64,
        .max_entries = 1856,
        .vs_threads = 336,
        .ps_threads_per_psd = 64,
        .mocs_index = 2};
    const struct IntelRcsMapping maps[] = {{UINT64_C(0xffffe000), 0x2000000, 16384, false}, /* Heap VAs cross 4 GiB */
        {UINT64_C(0x100008000), 0x2010000, 4096, false}, {UINT64_C(0x100010000), 0x2020000, 8192, true},
        {UINT64_C(0x100020000), 0x2030000, 4096, true}, {UINT64_C(0x100030000), 0x2040000, 4096, false}};
    struct IntelRcsRegion state = {state_page + 1, 0x600000, maps[4].physical, 4096};
    struct IntelOffscreenBatch b = {.batch = 0,
        .vertices = 1,
        .target = 2,
        .sync = 3,
        .upload = {upload + 1, 0x500000, 0x2000000, sizeof(upload) - 8}};
    struct IntelRenderSurface color = {.gpu_address = maps[2].address + 64,
        .allocation_size = 29 * 160,
        .width = 37,
        .height = 29,
        .pitch = 160,
        .format = INTEL_RENDER_RGBA8,
        .mocs_index = 2};
    const struct IntelVertexElement attr[] = {{0, INTEL_VERTEX_FLOAT4}, {16, INTEL_VERTEX_RGBA8_UNORM}};
    struct IntelVertexDraw draw = {.address = maps[1].address + 32,
        .size = 60,
        .count = 3,
        .stride = 20,
        .mocs_index = 2,
        .elements = attr,
        .element_count = 2,
        .x0 = 3,
        .y0 = 4,
        .x1 = 34,
        .y1 = 26};
    struct IntelRcsQueue queue = {0};
    struct SubmitTrace trace = {0};
    struct IntelRcsRegisters regs = {&trace, readReg, writeReg};
    CHECK(initIntelRcsQueue(&queue, &control_region, &table_region, maps, 5, 0x345, 0));
    memset(upload, 0xc3, sizeof(upload));
#define SUBMIT() submitIntelOffscreenDraw(&queue, &regs, &b, &color, &draw, program, &limits, true)
    CHECK(!SUBMIT());
    queue.enabled = true;
    queue.pinned = true;
    CHECK(!SUBMIT());
    struct IntelRcsEngine engine = {.regs = &regs, .queue = &queue, .render = {.requested = true}};
    CHECK(!qualifyIntelKblCache(&engine, 0x5917, 6, 1));
    CHECK(!qualifyIntelKblCache(&engine, 0x5917, 7, 1));
    trace.partition = 0x60000060;
    trace.outer[0] = 0x31;
    trace.outer[1] = 0x38;
    trace.l3 = 0x00300030;
    CHECK(!qualifyIntelKblCache(&engine, 0x5917, 7, 1) && !trace.gt);
    trace.l3 = 0x00170010;
    trace.outer[1] = 0x31;
    CHECK(qualifyIntelKblCache(&engine, 0x5917, 7, 1) && queue.uncached_mocs == 3 && !trace.gt);
    trace.outer[1] = 0x38;
    CHECK(qualifyIntelKblCache(&engine, 0x5917, 7, 1) && queue.uncached_mocs == 2 && !trace.gt);

    struct IntelRcsQueue rp_queue = queue;
    struct IntelRcsEngine rp_engine = {.regs = &regs, .queue = &rp_queue, .render = {.requested = true}};
    rp_engine.private_power.domain[INTEL_WAKE_RENDER].users = 1;
    trace.render = 1;
    trace.caps = 0x00060617;
    trace.limits = 5;
    trace.actual = 0x03000000;
    trace.request = 0x03018000;
    CHECK(qualifyIntelKblCache(&rp_engine, 0x5917, 7, 1) && trace.frequency_writes == 0);

    trace.limits = 255;
    CHECK(qualifyIntelKblCache(&rp_engine, 0x5917, 7, 1) &&
        trace.request == 0x22818000 && rp_engine.rps_command == trace.request &&
        trace.frequency_writes == 1 && !trace.gt);
    CHECK(closeIntelRcsEngine(&rp_engine, 1) && trace.request == 0x03018000 &&
        !rp_engine.rps_changed && trace.frequency_writes == 2 &&
        !trace.gt && !trace.render && !rp_queue.pinned);

    rp_queue = queue;
    rp_engine = (struct IntelRcsEngine){.regs = &regs, .queue = &rp_queue, .render = {.requested = true}};
    rp_engine.private_power.domain[INTEL_WAKE_RENDER].users = 1;
    trace.render = 1;
    trace.limits = 12;
    CHECK(qualifyIntelKblCache(&rp_engine, 0x5917, 7, 1) &&
        trace.request == 0x12018000 && rp_engine.rps_command == trace.request &&
        trace.frequency_writes == 3 && !trace.gt);
    CHECK(closeIntelRcsEngine(&rp_engine, 1) && trace.request == 0x03018000 &&
        !rp_engine.rps_changed && trace.frequency_writes == 4 &&
        !trace.gt && !trace.render && !rp_queue.pinned);

    // Never overwrite a newer power request made by another owner.
    rp_queue = queue;
    rp_engine = (struct IntelRcsEngine){.regs = &regs, .queue = &rp_queue, .render = {.requested = true}};
    rp_engine.private_power.domain[INTEL_WAKE_RENDER].users = 1;
    trace.render = 1;
    CHECK(qualifyIntelKblCache(&rp_engine, 0x5917, 7, 1) && trace.frequency_writes == 5);
    trace.request = 0x09018000;
    CHECK(closeIntelRcsEngine(&rp_engine, 1) && trace.request == 0x09018000 &&
        !rp_engine.rps_changed && trace.frequency_writes == 5 && !trace.gt && !trace.render);
    trace.caps = 0;

    memset(state_page, 0xc3, sizeof(state_page));
#define PREPARE() prepareIntelKblColorContext(&queue, &regs, 0x5917, 4, &state, 1)
    CHECK(!prepareIntelKblColorContext(&queue, &regs, 0x5912, 4, &state, 1));
    CHECK(!prepareIntelKblColorContext(&queue, &regs, 0x5917, 3, &state, 1));
    CHECK(state_page[1] == guard && trace.writes == 0);
    CHECK(!PREPARE() && queue.pending && queue.initial_state == INTEL_CONTEXT_INITIALIZING);
    CHECK(queue.state_mapping == 4 && trace.writes == 4 && queue.tail == 128);
    CHECK(address(control + 23 * 1024 + 16 + 1) == maps[4].address);
    const uint32_t* init_ring = control + 23 * 1024;
    CHECK(!init_ring[0] && intelGpuWord(init_ring[1]) == 0x11000007);
    CHECK(intelGpuWord(init_ring[2]) == 0x7004 && intelGpuWord(init_ring[3]) == 0x00420042);
    CHECK(intelGpuWord(init_ring[4]) == 0x7300 && intelGpuWord(init_ring[5]) == 0x80308030);
    CHECK(intelGpuWord(init_ring[6]) == 0x7014 && intelGpuWord(init_ring[7]) == 0x01000100);
    CHECK(intelGpuWord(init_ring[8]) == 0xe100 && intelGpuWord(init_ring[9]) == 0x00100010);
    CHECK(intelGpuWord(control[1024 + 27]) == 0x318103 && intelGpuWord(control[1024 + 29]) == 0x980);
    CHECK(!qualifyIntelKblCache(&engine, 0x5917, 7, 1));
    const uint32_t* indirect = control + 24 * 1024 + 64;
    CHECK(checkRestore(indirect, 0x318000, 0x40400800));
    CHECK(checkRestore(indirect, 0x318000, 0xb7000005));
    CHECK(intelGpuWord(indirect[0]) == 0x04000000 && intelGpuWord(indirect[1]) == 0x12400002);
    CHECK(intelGpuWord(indirect[2]) == 0xb118 && address(indirect + 3) == 0x318040);
    CHECK(intelGpuWord(indirect[6]) == 0x11000001 && intelGpuWord(indirect[8]) == 0x40600000);
    CHECK(intelGpuWord(indirect[9]) == 0x7a000004 && intelGpuWord(indirect[10]) == 0x00100020);
    CHECK(intelGpuWord(indirect[15]) == 0x14c00002 && intelGpuWord(indirect[16]) == 0xb118);
    CHECK(address(indirect + 17) == address(indirect + 3));
    CHECK(intelGpuWord(indirect[19]) == 0x7a000004 && intelGpuWord(indirect[20]) == 0x09104000);
    CHECK(address(indirect + 21) == 0x318080 && intelGpuWord(indirect[34]) == 0x04000001);
    for (unsigned i = 35; i < 48; ++i) {
        CHECK(!indirect[i]);
    }
    CHECK(state_page[0] == guard && state_page[1025] == guard && state_page[1 + 960] == guard);
    CHECK(intelGpuWord(state.cpu[885]) == 0x05000000 && intelGpuWord(state.cpu[898]) == 0x3f800000);
    const unsigned reloc[] = {490, 493, 495, 499};
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(address(state_page + 1 + reloc[i]) == (maps[4].address | 1));
    }
    CHECK(!SUBMIT() && !PREPARE() && trace.writes == 4);
    control[24 * 1024] = intelGpuWord(queue.sequence);
    control[24 * 1024 + 1] = intelGpuWord(~queue.sequence);
    control[1024 + 5] = intelGpuWord(queue.tail);
    CHECK(!PREPARE() && intelGpuWord(control[1024 + 3]) == 0x90009);
    trace.retired = true;
    CHECK(PREPARE() && PREPARE() && !queue.pending && trace.writes == 4);
    CHECK(intelGpuWord(control[1024 + 3]) == 0x90008 && queue.initial_state == INTEL_CONTEXT_SAVED);
    CHECK(!submitIntelRcsQueue(&queue, &regs, 4, &state, 0, 886 * 4));
    struct IntelUrbLimits oversized = limits;
    oversized.size = 384 * 1024;
    CHECK(!submitIntelOffscreenDraw(&queue, &regs, &b, &color, &draw, program, &oversized, true));
    queue.uncached_mocs = 3;
    CHECK(!SUBMIT());
    queue.uncached_mocs = 2;
    b.vertices = 4;
    CHECK(!SUBMIT());
    b.vertices = 1;
    b.sync = b.target;
    CHECK(!SUBMIT());
    b.sync = 3;
    b.vertices = b.target;
    CHECK(!SUBMIT());
    b.vertices = 1;
    b.upload.physical += 4096;
    CHECK(!SUBMIT());
    b.upload.physical -= 4096;
    color.allocation_size = maps[2].bytes;
    CHECK(!SUBMIT());
    color.allocation_size = 29 * 160;
    draw.size = 59;
    CHECK(!SUBMIT());
    draw.size = 60;
    CHECK(trace.writes == 4);
    for (unsigned i = 0; i < sizeof(upload) / sizeof(*upload); ++i)
        CHECK(upload[i] == guard);

    CHECK(SUBMIT() && queue.pending && trace.writes == 8);
    uint32_t* words = upload + 1;
    CHECK(intelGpuWord(words[0]) == 0x7a000004 && intelGpuWord(words[1]) == 0x101021);
    CHECK(intelGpuWord(words[7]) == 0xc0c && intelGpuWord(words[12]) == 0x69040300);
    CHECK(intelGpuWord(words[14]) == 0x105021 && address(words + 15) == maps[3].address);
    const uint32_t* sba = words + 19;
    CHECK(intelGpuWord(*sba) == 0x61010011);
    CHECK(address(sba + 4) == maps[0].address + 4096 + 0x41);
    CHECK(address(sba + 6) == maps[0].address + 8192 + 0x41);
    CHECK(address(sba + 10) == maps[0].address + 12288 + 0x41);
    CHECK(intelGpuWord(sba[16]) == 0x40);
    CHECK(intelGpuWord(sba[13]) == 4097 && intelGpuWord(sba[15]) == 4097);
    CHECK(intelGpuWord(words[39]) == 0x10440c && address(words + 40) == maps[3].address);
    CHECK(intelGpuWord(words[44]) == 0x7a000004 && !words[45]);
    CHECK(intelGpuWord(words[51]) == 0x104810 && address(words + 52) == maps[3].address);
    CHECK(address(words + 1024 + 8) == color.gpu_address && intelGpuWord(words[1024 + 16]) == 0);
    CHECK(intelGpuWord(words[2048 + 24]) == 0x40003 && intelGpuWord(words[2048 + 25]) == 0x190021);
    const uint8_t* eu = (const uint8_t*)(words + 3072);
    unsigned ps8_offset = (program->vs.size + 63) & ~63U;
    unsigned ps16_offset = (ps8_offset + program->ps8.size + 63) & ~63U;
    unsigned heap_size = (ps16_offset + program->ps16.size + 63) & ~63U;
    CHECK(!memcmp(eu, program->vs.code, program->vs.size));
    CHECK(!memcmp(eu + ps8_offset, program->ps8.code, program->ps8.size));
    CHECK(!memcmp(eu + ps16_offset, program->ps16.code, program->ps16.size));
    CHECK(eu[heap_size] == 0xc3);

    unsigned pos = 56, primitive_pos = 0, entries = 0, last = 0;
    while (pos < 1024) {
        unsigned h = intelGpuWord(words[pos]);
        if (h == 0x05000000)
            break;
        unsigned len = (h & 255) + 2;
        CHECK(len <= 1024 - pos);
        switch (h >> 16) {
            case 0x7830:
                CHECK(!entries++);
                break;
            case 0x7810:
                CHECK(entries++ == 1 && !address(words + pos + 1));
                break;
            case 0x7820:
                CHECK(entries++ == 2 && address(words + pos + 1) == ps8_offset &&
                    address(words + pos + 10) == ps16_offset);
                break;
            case 0x782a:
                CHECK(entries++ == 3 && intelGpuWord(words[pos + 1]) == 64);
                break;
            case 0x780e:
                CHECK(intelGpuWord(words[pos + 1]) == 193);
                break;
            case 0x791c:
                CHECK(intelGpuWord(words[pos + 8]) == 0x00880000);
                break;
            case 0x7805:
                CHECK(entries++ == 4 && intelGpuWord(words[pos + 1]) == 0xe0040000);
                break;
            case 0x7808:
                CHECK(entries++ == 5 && address(words + pos + 2) == draw.address);
                break;
            case 0x7b00:
                CHECK(entries++ == 6 && intelGpuWord(words[pos + 2]) == 3);
                primitive_pos = pos;
                break;
        }
        last = pos;
        pos += len;
    }
    CHECK(entries == 7 && last == primitive_pos && pos + 1 < 1024);
    CHECK(intelGpuWord(words[pos]) == 0x05000000 && words[pos + 1] == guard);
    CHECK(words[1024 + 24] == guard && intelGpuWord(words[2048 + 48]) == 1 && words[2048 + 54] == guard &&
        upload[0] == guard && upload[4097] == guard);
    CHECK(!pollIntelRcsQueue(&queue, &regs, 1));
    CHECK(!SUBMIT() && trace.writes == 8);
    const uint32_t* ring = control + 23 * 1024 + 32;
    CHECK(intelGpuWord(ring[0]) == 0x18800101 && address(ring + 1) == maps[0].address);
    CHECK(intelGpuWord(ring[4]) == 0x7a000004 && intelGpuWord(ring[5]) == 0x01105021);
    control[24 * 1024] = intelGpuWord(queue.sequence);
    control[24 * 1024 + 1] = intelGpuWord(~queue.sequence);
    control[1024 + 5] = intelGpuWord(queue.tail);
    CHECK(!pollIntelRcsQueue(&queue, &regs, 1));
    trace.retired = true;
    CHECK(pollIntelRcsQueue(&queue, &regs, 1));
    _Alignas(4) uint32_t v[17];
    memset(v, 0xc3, sizeof(v));
    struct IntelRcsRegion fill_vertices = {v + 1, 0x510000, maps[1].physical, 60};
    unsigned submit_count = trace.writes;
#define FILL(x, y, w, h, p) submitIntelRcsFill(&queue, &regs, &b, &fill_vertices, &color, x, y, w, h, p, &limits)
    CHECK(!FILL(36, 28, 2, 1, 0) && !FILL(0, 0, UINT32_MAX, 1, 0) && !FILL(0, 0, 1, 0, 0));
    ++fill_vertices.physical;
    CHECK(!FILL(0, 0, 1, 1, 0));
    --fill_vertices.physical;
    b.vertices = b.target;
    CHECK(!FILL(0, 0, 1, 1, 0));
    b.vertices = 1;
    CHECK(trace.writes == submit_count && v[5] == guard);

    for (unsigned i = 0; i < 6; ++i) {
        const enum IntelRenderFormat formats[] = {INTEL_RENDER_RGB565, INTEL_RENDER_BGRA8, INTEL_RENDER_RGBA8};
        const uint32_t pens[] = {0x1af8, 0x4ca773d1, 0x73a74cd1};
        const uint32_t vertex_colors[] = {0xffd600ff, 0xd14ca773, 0xd14ca773};
        unsigned n = i % 3;
        color.format = formats[n];
        unsigned x = i & 1 ? 2 : 3;
        unsigned y = i & 1 ? 4 : 3;
        CHECK(FILL(x, y, 17, 15, pens[n]));
        CHECK(queue.pending && trace.writes == submit_count + (i + 1) * 4);
        CHECK(!FILL(x, y, 17, 15, ~pens[n]));
        for (unsigned vert = 0; vert < 3; ++vert) {
            uint32_t* pos = v + 1 + 5 * vert;
            CHECK(intelGpuWord(pos[0]) == (vert == 1 ? 0x40400000U : 0xbf800000U));
            CHECK(intelGpuWord(pos[1]) == (vert == 2 ? 0x40400000U : 0xbf800000U));
            CHECK(!pos[2] && intelGpuWord(pos[3]) == 0x3f800000 && intelGpuWord(pos[4]) == vertex_colors[n]);
        }
        CHECK(v[0] == guard && v[16] == guard);
        CHECK(intelGpuWord(words[2048 + 24]) == (y << 16 | x));
        CHECK(intelGpuWord(words[2048 + 25]) == ((y + 14) << 16 | (x + 16)));
        CHECK(!pollIntelRcsQueue(&queue, &regs, 1));
        control[24 * 1024] = intelGpuWord(queue.sequence);
        control[24 * 1024 + 1] = intelGpuWord(~queue.sequence);
        control[1024 + 5] = intelGpuWord(queue.tail);
        trace.retired = true;
        CHECK(pollIntelRcsQueue(&queue, &regs, 1));
    }
#undef FILL
    CHECK(!releaseIntelRcsQueue(&queue, &regs, 0));
    queue.pinned = false; /* Model the owner dropping its wake/engine claim. */
    CHECK(releaseIntelRcsQueue(&queue, &regs, 0));

    return 1;
}

static int checkDrawConstants(const struct IntelLinkedColor* original)
{
    static uint32_t heap[5 * 1024 + 2];
    struct IntelRcsMapping maps[] = {
        {UINT64_C(0xffffe000), 0x2000000, 20480, false},
        {UINT64_C(0x100008000), 0x2010000, 4096, false},
        {UINT64_C(0x100010000), 0x2020000, 8192, true},
        {UINT64_C(0x100020000), 0x2030000, 4096, true},
    };
    struct IntelRcsQueue queue = {.storage = control_region, .mappings = maps, .mapping_count = 4,
        .enabled = true, .pinned = true, .initial_state = INTEL_CONTEXT_SAVED, .state_mapping = 4,
        .uncached_mocs = 2};
    const struct IntelUrbLimits limits = {32768, 128 * 1024, 64, 1856, 336, 64, 2};
    const struct IntelRenderSurface color = {maps[2].address + 64, 29 * 160, 37, 29, 160, INTEL_RENDER_RGBA8, 2};
    const struct IntelVertexElement attr[] = {{0, INTEL_VERTEX_FLOAT4}, {16, INTEL_VERTEX_RGBA8_UNORM}};
    const struct IntelVertexDraw draw = {.address = maps[1].address, .size = 60, .count = 3,
        .stride = 20, .mocs_index = 2, .elements = attr, .element_count = 2,
        .x0 = 3, .y0 = 3, .x1 = 34, .y1 = 26};

    struct IntelLinkedColor program = *original;
    program.uniform_words[0] = 4;
    program.uniform_words[1] = 1;
    uint32_t vertex[4] = {0x3f800000, 0x40000000, 0x3e800000, 0x3e000000};
    _Alignas(4) struct {
        uint16_t padding;
        uint32_t word;
    } fragment = {0, 0x3f800000};
    CHECK((uintptr_t)&fragment.word % 4 == _Alignof(uint32_t) % 4);
    struct IntelDrawConstants constants = {{vertex, &fragment.word}, {4, 1}};
    struct IntelOffscreenBatch batch = {.batch = 0, .vertices = 1, .target = 2, .sync = 3,
        .upload = {heap + 1, 0x500000, maps[0].physical, maps[0].bytes},
        .constants = &constants};
    memset(heap, 0xc3, sizeof(heap));

#define ENCODE() encodeIntelOffscreenDraw(&queue, &batch, &color, &draw, &program, &limits, false)
    maps[0].bytes = 16384;
    CHECK(!ENCODE());
    maps[0].bytes = 20480;
    constants.words[1] = 0;
    CHECK(!ENCODE());
    constants.words[1] = 1;
    constants.data[1] = NULL;
    CHECK(!ENCODE());
    constants.data[1] = &fragment.word;
    for (unsigned i = 0; i < sizeof(heap) / sizeof(*heap); ++i) {
        CHECK(heap[i] == guard);
    }

    size_t count = ENCODE();
    CHECK(count > INTEL_COLOR_PIPELINE_WORDS);
    uint32_t* words = heap + 1;
    CHECK(intelGpuWord(words[19 + 15]) == 4097);
    CHECK(address(words + 1024 + 2048 / 4 + 8) == maps[0].address + 16384);
    CHECK(address(words + 1024 + 2112 / 4 + 8) == maps[0].address + 16384 + 64);
    CHECK(intelGpuWord(words[1024 + 2176 / 4]) == 2048);
    CHECK(!words[1024 + 128 / 4]);
    CHECK(intelGpuWord(words[1024 + 128 / 4 + 1]) == 2112);

    unsigned seen = 0;
    for (size_t i = 56; i < count;) {
        uint32_t op = intelGpuWord(words[i]);
        if (op == 0x05000000) {
            break;
        }
        size_t length = (op & 255) + 2;
        CHECK(length <= count - i);
        if (op == 0x78260000) {
            CHECK(intelGpuWord(words[i + 1]) == 2176);
            seen |= 1;
        } else if (op == 0x782a0000) {
            CHECK(intelGpuWord(words[i + 1]) == 128);
            seen |= 2;
        } else if (op == 0x78100007) {
            CHECK(intelGpuWord(words[i + 3]) == 1U << 18);
            seen |= 4;
        } else if (op == 0x7820000a) {
            CHECK((intelGpuWord(words[i + 3]) >> 18 & 255) == 2);
            seen |= 8;
        }
        i += length;
    }
    CHECK(seen == 15);

    static _Alignas(4) uint32_t direct_heap[sizeof(heap) / sizeof(*heap)];
    static _Alignas(4) uint32_t direct_commands[1026];
    memset(direct_heap, 0xc3, sizeof(direct_heap));
    memset(direct_commands, 0xc3, sizeof(direct_commands));
    batch.upload.cpu = direct_heap + 1;
    CHECK(encodeIntelOffscreenDrawTo(&queue, &batch, &color, &draw, &program, &limits,
        false, direct_commands + 1, count - 1) == count);
    for (unsigned i = 0; i < sizeof(direct_heap) / sizeof(*direct_heap); ++i) {
        CHECK(direct_heap[i] == guard);
    }
    for (unsigned i = 0; i < sizeof(direct_commands) / sizeof(*direct_commands); ++i) {
        CHECK(direct_commands[i] == guard);
    }
    CHECK(encodeIntelOffscreenDrawTo(&queue, &batch, &color, &draw, &program, &limits,
        false, direct_commands + 1, count) == count);
    CHECK(!memcmp(direct_commands + 1, words, count * sizeof(*words)));
    CHECK(direct_commands[0] == guard && direct_commands[count + 1] == guard);
    for (unsigned i = 0; i < count; ++i) {
        CHECK(direct_heap[i + 1] == guard);
    }
    CHECK(!memcmp(direct_heap + 1 + count, words + count, sizeof(heap) - (count + 1) * sizeof(*words)));
    batch.upload.cpu = heap + 1;

    vertex[0] = fragment.word = 0;
    CHECK(intelGpuWord(words[4096]) == 0x3f800000 && intelGpuWord(words[4096 + 16]) == 0x3f800000);
    for (unsigned i = 4; i < 16; ++i) {
        CHECK(!words[4096 + i]);
    }
    for (unsigned i = 17; i < 32; ++i) {
        CHECK(!words[4096 + i]);
    }
    CHECK(words[4096 + 32] == guard && heap[0] == guard && heap[5 * 1024 + 1] == guard);
    CHECK((intelGpuWord(words[1024 + 2048 / 4 + 1]) >> 25) == 2);
    CHECK((intelGpuWord(words[1024 + 2112 / 4 + 1]) >> 25) == 2);
    queue.constant_mocs = 9;
    CHECK(ENCODE() == count);
    CHECK((intelGpuWord(words[1024 + 2048 / 4 + 1]) >> 25) == 9);
    CHECK((intelGpuWord(words[1024 + 2112 / 4 + 1]) >> 25) == 9);
    CHECK(intelGpuWord(words[1024 + 1]) == intelGpuWord(direct_heap[1 + 1024 + 1]));
    CHECK(!words[4096] && !words[4096 + 16]);
    puts("Gen9 VS/PS uniform tables, per-draw snapshots, endian conversion and guards passed");
#undef ENCODE
    return 1;
}

static void releaseTestLease(void* snapshot)
{
    ++*(unsigned*)snapshot;
}

static int checkDrawRewind(void)
{
    const uint32_t end = intelGpuWord(0x05000000);
    uint32_t firstWords[8] = {0, end};
    uint32_t secondWords[8] = {0, end};
    unsigned previous = 0, rejectedFirst = 0, rejectedSecond = 0;
    struct IntelStreamDraw firstRecords[2] = {{0, {&previous, releaseTestLease}}};
    struct IntelStreamDraw secondRecords[2] = {0};
    struct IntelDrawStream streams[] = {
        {.upload.cpu = secondWords, .records = secondRecords, .capacity = 2},
        {.upload.cpu = firstWords, .records = firstRecords, .capacity = 2, .count = 1, .words = 2, .ticket = 9}
    };
    struct IntelDrawStreams queue = {.streams = streams, .capacity = 2, .first = 1, .used = 1, .issued = 9};
    struct IntelDrawCheckpoint checkpoint;

    checkpointIntelDraws(&queue, &checkpoint);
    firstWords[1] = 0;
    streams[1].words = 4;
    streams[1].count = 2;
    streams[1].sealed = true;
    firstRecords[1].lease = (struct IntelDrawLease){&rejectedFirst, releaseTestLease};
    streams[0].words = 2;
    streams[0].count = 1;
    streams[0].ticket = 10;
    secondRecords[0].lease = (struct IntelDrawLease){&rejectedSecond, releaseTestLease};
    queue.used = 2;
    queue.issued = 10;

    rewindIntelDraws(&queue, &checkpoint);
    CHECK(queue.used == 1 && queue.issued == 9 && queue.first == 1);
    CHECK(!previous && rejectedFirst == 1 && rejectedSecond == 1);
    CHECK(streams[1].count == 1 && streams[1].words == 2 && !streams[1].sealed && firstWords[1] == end);
    CHECK(streams[1].ticket == 9 && !streams[0].count && !streams[0].words && !streams[0].ticket);

    streams[1].sealed = true;
    queue.running = true;
    checkpointIntelDraws(&queue, &checkpoint);
    rewindIntelDraws(&queue, &checkpoint);
    CHECK(queue.running && streams[1].sealed && firstWords[1] == end && !previous);
    puts("Intel batch rollback preserved earlier commands and released rejected resource leases");
    return 1;
}

int testIntelOffscreenBatch(void)
{
    /* The three immutable inputs are temporary sentinels. Genuine compiled
     * Intel shader bytes are independently injected into this path by the
     * offscreen oracle; this test targets ownership rather than EU semantics. */
    const uint8_t vertex[8] = {0xbc}, fragment[8] = {0xf1};
    const struct IntelLinkedColor program = {
        .vs = {vertex, 8, 2}, .ps8 = {fragment, 8, 3}, .ps16 = {fragment, 8, 3}, .vue_slots = 2, .vs_read_length = 1};
    for (unsigned pen = 0; pen <= 65535; ++pen) {
        uint32_t rgba;
        CHECK(intelRcsFillColor(INTEL_RENDER_RGB565, pen, &rgba));
        unsigned red = ((rgba & 255) * 31 + 127) / 255;
        unsigned green = (((rgba >> 8) & 255) * 63 + 127) / 255;
        unsigned blue = (((rgba >> 16) & 255) * 31 + 127) / 255;
        CHECK((rgba >> 24) == 255);
        CHECK((red << 11 | green << 5 | blue) == ((pen & 255) << 8 | pen >> 8));
    }
    puts("P96 RGB565PC 65536 solid pens match native memory bytes after UNORM conversion");
    if (!checkIntelOffscreenProgram(&program) || !checkDrawConstants(&program) || !checkDrawRewind()) {
        return 0;
    }
    puts("KBL G0 MOCS/URB qualification, trusted workaround ring, coherent L3 and SLM restore, guarded 3D batch and "
         "ring retirement passed");
    return 1;
}
