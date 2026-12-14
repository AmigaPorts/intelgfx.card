/* SPDX-License-Identifier: MPL-2.0 */
#include "render_queue.h"
#include "render_memory.h"

/* Kaby Lake PRM vol. 5, Legacy Mode with 48-bit VA. This driver uses 4 KiB
 * pages, the low canonical VA half and the client GPU's 39-bit physical bus.
 * Page permission and presence are bits 1 and 0, including in upper levels. */
static bool span(uint64_t address, uint32_t bytes, unsigned address_bits)
{
    uint64_t limit = UINT64_C(1) << address_bits;
    return bytes && !(bytes & 4095) && !(address & 4095) && address < limit && bytes <= limit - address;
}

uint32_t sizeIntelRcsTables(const struct IntelRcsMapping* mappings, unsigned count)
{
    uint64_t previous_end = 0;
    uint32_t previous_table = UINT32_MAX;
    uint32_t pages = 1;
    if (!mappings || !count) {
        return 0;
    }

    for (unsigned i = 0; i < count; ++i) {
        const struct IntelRcsMapping* m = &mappings[i];
        if (!span(m->address, m->bytes, 47) || !span(m->physical, m->bytes, 39) ||
            m->address < previous_end) {
            return 0;
        }

        uint64_t last = m->address + m->bytes - 1;
        // A 47-bit VA has a 26-bit leaf-table index. Each parent covers
        // 512 of its children. Count a shared first table only once.
        uint32_t first = m->address >> 21;
        uint32_t end = last >> 21;
        uint32_t previous = previous_table;
        previous_table = end;

        for (unsigned level = 0; level < 3; ++level) {
            pages += end - first + (first != previous);
            first >>= 9;
            end >>= 9;
            previous >>= 9;
        }
        if (pages > UINT32_MAX / 4096) {
            return 0;
        }
        previous_end = last + 1;
    }
    return pages * 4096;
}

static void writeEntry(volatile uint32_t* table, unsigned index, uint64_t physical, bool writable)
{
    table[2 * index] = intelGpuWord((uint32_t)physical | (writable ? 3U : 1U));
    table[2 * index + 1] = intelGpuWord(physical >> 32);
}

bool buildIntelRcsTables(const struct IntelRcsRegion* storage,
    const struct IntelRcsMapping* mappings, unsigned count)
{
    uint32_t bytes = sizeIntelRcsTables(mappings, count);
    if (!bytes || !storage || !storage->cpu || (uintptr_t)storage->cpu % 4 ||
        bytes > storage->bytes || !span(storage->physical, bytes, 39)) {
        return false;
    }

    for (unsigned i = 0; i < count; ++i) {
        if (storage->physical < mappings[i].physical + mappings[i].bytes &&
            mappings[i].physical < storage->physical + bytes) {
            return false;
        }
    }

    /* Build only while inactive. Leave all unmapped entries nonpresent.
     * With sorted VAs each table is allocated on its first encounter. */
    for (unsigned i = 0; i < bytes / 4; ++i) {
        storage->cpu[i] = 0;
    }

    uint32_t next_page = 1;
    uint32_t path[4] = {0};
    uint64_t previous = UINT64_MAX;
    for (unsigned i = 0; i < count; ++i) {
        const struct IntelRcsMapping* m = &mappings[i];
        for (uint32_t page = 0; page < m->bytes / 4096; ++page) {
            uint64_t address = m->address + (uint64_t)page * 4096;
            for (unsigned level = 0; level < 3; ++level) {
                unsigned shift = 39 - 9 * level;
                uint64_t prefix = address >> shift;
                if (prefix != (previous >> shift)) {
                    path[level + 1] = next_page++;
                    writeEntry(storage->cpu + path[level] * 1024, prefix & 511,
                        storage->physical + (uint64_t)path[level + 1] * 4096, true);
                }
            }
            writeEntry(storage->cpu + path[3] * 1024, (address >> 12) & 511,
                m->physical + (uint64_t)page * 4096, m->writable);
            previous = address;
        }
    }
    return true;
}
