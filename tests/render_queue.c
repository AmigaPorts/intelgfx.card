/* SPDX-License-Identifier: MPL-2.0 */
#include "render_queue.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { printf("Failed at line %d\n", __LINE__); return 20; } } while (0)

static uint32_t queue_mem[INTEL_RCS_QUEUE_BYTES / 4 + 2], table_mem[20 * 1024 + 2], batch_mem[2048];
static const struct IntelRcsRegion control = {queue_mem + 1, 0x300000, 0x1300000, INTEL_RCS_QUEUE_BYTES};
static const struct IntelRcsRegion tables = {table_mem + 1, 0x400000, UINT64_C(0x110000000), 20 * 4096};
static const struct IntelRcsRegion batch_region = {batch_mem, 0x500000, 0x2600000, 8192};
static const struct IntelRcsMapping maps[] = {
    {0x1ff000, UINT64_C(0x400100000), 8192, true},
    {0x3ffff000, 0x100000, 8192, true},
    {UINT64_C(0x13ffff000), 0x2600000, 8192, false},
    {UINT64_C(0x7ffffff000), 0x2800000, 8192, false}
};

static uint32_t readLe(const volatile uint32_t* words)
{
    const volatile uint8_t* b = (const volatile uint8_t*)words;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static void writeLe(volatile uint32_t* words, uint32_t value)
{
    volatile uint8_t* b = (volatile uint8_t*)words;
    for (unsigned i = 0; i < 4; ++i) {
        b[i] = value >> (8 * i);
    }
}

/* Decode the context's own page-directory pointer and follow the hardware
 * address fields through all levels, independent of the builder's layout. */
static uint64_t walk(uint64_t address, bool* writable)
{
    volatile uint32_t* image = control.cpu + 1024;
    uint64_t physical = ((uint64_t)readLe(image + 49) << 32) | readLe(image + 51);
    *writable = true;
    for (int shift = 39; shift >= 12; shift -= 9) {
        if (physical < tables.physical || physical >= tables.physical + tables.bytes || (physical & 4095)) {
            return UINT64_MAX;
        }

        unsigned index = (physical - tables.physical) / 4 + ((address >> shift) & 511) * 2;
        uint64_t pte = ((uint64_t)readLe(tables.cpu + index + 1) << 32) | readLe(tables.cpu + index);
        if (!(pte & 1) || (pte & 0xffc)) {
            return UINT64_MAX;
        }
        *writable &= (pte & 2) != 0;
        physical = pte & ~UINT64_C(4095);
    }
    return physical + (address & 4095);
}

struct RegisterFile {
    uint32_t mode, status, pointers, event, id, writes[4], acknowledgments;
    unsigned submitted;
};

static uint32_t readRegister(void* user, uint32_t reg)
{
    struct RegisterFile* hw = user;
    if (reg == 0x229c) return hw->mode;
    if (reg == 0x2080) return control.ggtt + INTEL_RCS_HWS_OFFSET;
    if (reg == 0x2234) return hw->status;
    if (reg == 0x23a0) return hw->pointers;
    if (reg == 0x2370 + (hw->pointers & 7) * 8) return hw->event;
    if (reg == 0x2374 + (hw->pointers & 7) * 8) return hw->id;
    return UINT32_MAX;
}

static void writeRegister(void* user, uint32_t reg, uint32_t value)
{
    struct RegisterFile* hw = user;
    if (reg == 0x2230) {
        hw->writes[hw->submitted++ % 4] = value;
    } else if (reg == 0x23a0 && (value >> 16) == 0x0700) {
        hw->pointers = (value & 0x0700) | (hw->pointers & 7);
        hw->acknowledgments++;
    }
}

int testIntelOffscreenBatch(void);
int testIntelColorPipeline(void);
int testIntelVertexDraw(void);
int testIntelRcsEngine(void);
int testIntelRcsWake(void);
#ifdef INTEL_TEST_PCI_REGION
int testIntelRcsRegion(void);
#endif

int main(void)
{
    CHECK(testIntelOffscreenBatch());
    CHECK(testIntelRcsWake());
    CHECK(testIntelRcsEngine());
    CHECK(testIntelVertexDraw());
    CHECK(testIntelColorPipeline());
#ifdef INTEL_TEST_PCI_REGION
    CHECK(testIntelRcsRegion());
#endif
    struct IntelRcsQueue queue = {0};
    struct IntelRcsMapping invalid[2] = {maps[0], maps[1]};
    const struct IntelRcsMapping high[] = {
        {(UINT64_C(1) << 47) - 3 * 4096, 0x100000, 4096, true},
        {(UINT64_C(1) << 47) - 4096, 0x102000, 4096, false}
    };
    CHECK(sizeIntelRcsTables(high, 2) == 4 * 4096);
    memset(queue_mem, 0xfa, sizeof(queue_mem));
    memset(table_mem, 0xfa, sizeof(table_mem));

    invalid[1].address = maps[0].address;
    CHECK(!sizeIntelRcsTables(invalid, 2));
    invalid[1] = maps[1];
    invalid[1].physical = UINT64_C(1) << 39;
    CHECK(!sizeIntelRcsTables(invalid, 2));
    invalid[1] = maps[1];
    invalid[1].physical = maps[0].physical;
    CHECK(!initIntelRcsQueue(&queue, &control, &tables, invalid, 2, 1, 0));
    invalid[1].physical = tables.physical;
    CHECK(!initIntelRcsQueue(&queue, &control, &tables, invalid, 2, 1, 0));
    invalid[1].physical = control.physical;
    CHECK(!initIntelRcsQueue(&queue, &control, &tables, invalid, 2, 1, 0));
    struct IntelRcsRegion small = tables;
    small.bytes = sizeIntelRcsTables(maps, 4) - 1;
    CHECK(!initIntelRcsQueue(&queue, &control, &small, maps, 4, 1, 0));
    CHECK(control.cpu[0] == 0xfafafafa && tables.cpu[0] == 0xfafafafa);

    CHECK(initIntelRcsQueue(&queue, &control, &tables, maps, 4, 0x1234, 0x12345678));
    CHECK(!initIntelRcsQueue(&queue, &control, &tables, maps, 4, 0x1234, 0));
    CHECK(!queue.pending && queue_mem[0] == 0xfafafafa);
    CHECK(queue_mem[INTEL_RCS_QUEUE_BYTES / 4 + 1] == 0xfafafafa);
    CHECK(table_mem[0] == 0xfafafafa && tables.cpu[sizeIntelRcsTables(maps, 4) / 4] == 0xfafafafa);
    CHECK(readLe(control.cpu + 1024 + 67) == 0x12345678);
    CHECK(readLe(control.cpu + 1024 + 9) == control.ggtt + 23 * 4096);
    CHECK(readLe(control.cpu + 1024 + 11) == 1);

    bool writable;
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(walk(maps[i].address - 1, &writable) == UINT64_MAX);
        CHECK(walk(maps[i].address, &writable) == maps[i].physical && writable == maps[i].writable);
        CHECK(walk(maps[i].address + 8191, &writable) == maps[i].physical + 8191 && writable == maps[i].writable);
        CHECK(walk(maps[i].address + 8192, &writable) == UINT64_MAX);
    }

    queue.enabled = true; /* Standalone command-stream model. */
    struct RegisterFile hw = {.mode = 0x8000, .pointers = 7};
    const struct IntelRcsRegisters regs = {&hw, readRegister, writeRegister};
    CHECK(!submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 8, 24)); /* Missing terminator */
    writeLe(batch_mem + 7, 0x05000000);
    CHECK(!submitIntelRcsQueue(&queue, &regs, 0, &batch_region, 8, 24)); /* Writable mapping */
    CHECK(!submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 4, 24));
    CHECK(!submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 8184, 24));
    hw.status = 8;
    CHECK(!submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 8, 24));
    hw.status = 0;
    hw.mode = 0;
    CHECK(!submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 8, 24));
    hw.mode = 0x8000;
    hw.pointers = 0x102;
    CHECK(!submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 8, 24));
    hw.pointers = 7;
    CHECK(!hw.submitted);
    queue.sequence = UINT32_MAX - 1;

    for (unsigned pass = 0; pass < 130; ++pass) {
        uint32_t old_tail = queue.tail;
        CHECK(submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 8, 24));
        CHECK(queue.pending && queue.sequence && queue.tail == ((old_tail + 64) & 4095));
        CHECK(hw.writes[0] == 0 && hw.writes[1] == 0 && hw.writes[2] == 0x1234 &&
            hw.writes[3] == (control.ggtt | 0x119));

        volatile uint32_t* ring = control.cpu + 23 * 1024 + old_tail / 4;
        volatile uint32_t* fence = control.cpu + 24 * 1024;
        CHECK(readLe(ring) == 0x18800101 && readLe(ring + 1) == 0x3ffff008 && readLe(ring + 2) == 1);
        CHECK(readLe(ring + 4) == 0x7a000004 && readLe(ring + 5) == 0x01105021);
        CHECK(readLe(ring + 6) == control.ggtt + 24 * 4096);
        CHECK(readLe(ring + 8) == queue.sequence && readLe(ring + 9) == ~queue.sequence);
        CHECK(!submitIntelRcsQueue(&queue, &regs, 2, &batch_region, 8, 24));
        CHECK(!pollIntelRcsQueue(&queue, &regs, 3));
        CHECK(!releaseIntelRcsQueue(&queue, &regs, 1) && queue.pending);

        writeLe(fence, queue.sequence);
        CHECK(!pollIntelRcsQueue(&queue, &regs, 1));
        writeLe(fence + 1, ~queue.sequence);
        CHECK(!pollIntelRcsQueue(&queue, &regs, 1)); /* Old saved head */
        writeLe(control.cpu + 1024 + 5, queue.tail);
        CHECK(!pollIntelRcsQueue(&queue, &regs, 1)); /* No fresh context switch */
        hw.pointers = (hw.pointers & 0x700) | ((2 * pass + 1) % 6);
        hw.event = 2;  /* Preempted */
        hw.id = 0x1234;
        CHECK(!pollIntelRcsQueue(&queue, &regs, 1));
        hw.event = 0x18;
        hw.id = 0xbeef;
        CHECK(!pollIntelRcsQueue(&queue, &regs, 1));
        hw.id = 0x1234;
        hw.status = 0x4000;
        CHECK(!pollIntelRcsQueue(&queue, &regs, 1));
        hw.status = 0;
        CHECK(pollIntelRcsQueue(&queue, &regs, 1) && !queue.pending);
        CHECK(hw.acknowledgments == pass + 1);
    }
    CHECK(releaseIntelRcsQueue(&queue, &regs, 0) && !queue.storage.cpu);
    puts("Gen9 PPGTT translation and guards, RCS context, 130 ring submissions and fence retirement passed");
    return 0;
}
