/* SPDX-License-Identifier: MPL-2.0 */
#include "render_workspace.h"

enum { PAGE = 4096 };
static const uint64_t pixel_va = UINT64_C(1) << 32;

static uint64_t roundPages(uint64_t bytes)
{
    return (bytes + PAGE - 1) & ~UINT64_C(4095);
}

static uint32_t planWorkspace(const struct IntelUploadBudget* budget, uint32_t board_bytes,
    struct IntelRcsMapping maps[INTEL_RENDER_PIXELS + 2], uint32_t* table_bytes)
{
    if (!budget || !budget->instructions || !budget->vertices || !budget->texels ||
        !board_bytes || (board_bytes & 4095)) {
        return 0;
    }

    /* Commands, SURFACE and DYNAMIC each have a separate page before
     * the alignment-checked EU instruction heap. These are private virtual
     * addresses in the card's PPGTT, independent of firmware BAR placement. */
    uint64_t heap = 3 * PAGE + roundPages(budget->instructions) + roundPages(budget->uniforms);
    uint64_t sizes[INTEL_RENDER_PIXELS] = {heap, roundPages(budget->vertices), roundPages(budget->texels),
        PAGE, PAGE, heap, heap, heap, PAGE, PAGE};
    uint64_t address = 0x10000;
    uint64_t total = INTEL_RCS_QUEUE_BYTES;
    for (unsigned i = 0; i < INTEL_RENDER_PIXELS; ++i) {
        if (sizes[i] > UINT32_MAX || sizes[i] > pixel_va - address) {
            return 0;
        }
        maps[i] = (struct IntelRcsMapping){address, 0, (uint32_t)sizes[i], i == INTEL_RENDER_SYNC};
        address += sizes[i];
        total += sizes[i];
    }

    /* Splitting out the workspace during allocation can only remove pages.
     * Reserve enough page tables for either placement within card memory. */
    maps[INTEL_RENDER_PIXELS] = (struct IntelRcsMapping){pixel_va, 0, board_bytes, true};
    *table_bytes = sizeIntelRcsTables(maps, INTEL_RENDER_PIXELS + 1);
    total += *table_bytes;
    return *table_bytes && total < board_bytes ? (uint32_t)total : 0;
}

uint32_t sizeIntelRenderWorkspace(const struct IntelUploadBudget* budget, uint32_t board_bytes)
{
    struct IntelRcsMapping maps[INTEL_RENDER_PIXELS + 2];
    uint32_t tables;
    return planWorkspace(budget, board_bytes, maps, &tables);
}

static struct IntelRcsRegion subregion(const struct IntelRcsRegion* region, uint32_t at, uint32_t size)
{
    return (struct IntelRcsRegion){region->cpu + at / 4, region->ggtt + at, region->physical + at, size};
}

bool arrangeIntelRenderWorkspace(struct IntelRenderWorkspace* result, const struct IntelUploadBudget* budget,
    const struct IntelRcsRegion* owned, uintptr_t board_cpu, uint32_t board_ggtt,
    uint64_t board_physical, uint32_t board_bytes)
{
    if (!result || !owned || !owned->cpu || (uintptr_t)owned->cpu < board_cpu ||
        (uintptr_t)owned->cpu - board_cpu >= board_bytes || owned->ggtt < board_ggtt ||
        board_bytes > (UINT64_C(1) << 32) - board_ggtt) {
        return false;
    }

    struct IntelRenderWorkspace s = {0};
    uint32_t table_bytes;
    uint32_t needed = planWorkspace(budget, board_bytes, s.maps, &table_bytes);
    uint32_t start = (uintptr_t)owned->cpu - board_cpu;
    if (!needed || owned->bytes < needed || start != owned->ggtt - board_ggtt ||
        owned->physical < board_physical || start != owned->physical - board_physical ||
        !initIntelP96Aperture(&s.aperture, board_cpu, board_physical, board_bytes, pixel_va, start, needed)) {
        return false;
    }

    s.control = subregion(owned, 0, INTEL_RCS_QUEUE_BYTES);
    s.tables = subregion(owned, s.control.bytes, table_bytes);
    uint32_t offset = s.control.bytes + table_bytes;
    for (unsigned i = 0; i < INTEL_RENDER_PIXELS; ++i) {
        s.storage[i] = subregion(owned, offset, s.maps[i].bytes);
        s.maps[i].physical = s.storage[i].physical;
        offset += s.maps[i].bytes;
    }
    for (unsigned i = 0; i < s.aperture.count; ++i) {
        s.maps[INTEL_RENDER_PIXELS + i] = s.aperture.pixels[i];
    }

    s.map_count = INTEL_RENDER_PIXELS + s.aperture.count;
    *result = s;
    return true;
}
