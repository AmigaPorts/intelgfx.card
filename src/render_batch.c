/* SPDX-License-Identifier: MPL-2.0 */
#include "render_batch.h"
#include "render_memory.h"
#include "render_constants.h"
#include <intelgfx/program.h>

enum { PAGE = 4096, SURFACE = PAGE, DYNAMIC = 2 * PAGE, INSTRUCTIONS = 3 * PAGE };
enum { VS_CONST_SURFACE = 2048, PS_CONST_SURFACE = 2112, VS_CONST_TABLE = 2176 };

struct ConstantState {
    uint32_t descriptor[2][16];
    unsigned offset[2], padded_bytes[2], instruction_bytes;
};

static bool prepareConstants(struct ConstantState* state, const struct IntelRcsMapping* batch,
    const struct IntelDrawConstants* source, const struct IntelLinkedColor* program, unsigned mocs)
{
    unsigned total = 0;
    for (unsigned stage = 0; stage < 2; ++stage) {
        unsigned words = source ? source->words[stage] : 0;
        if (words != program->uniform_words[stage] || words > INTEL_PROGRAM_MAX_UNIFORM_WORDS ||
            (words && (!source->data[stage] || (uintptr_t)source->data[stage] % _Alignof(uint32_t)))) {
            return false;
        }
        state->padded_bytes[stage] = (words * 4 + 63) & ~63U;
        total += state->padded_bytes[stage];
    }

    unsigned uniform_pages = (total + PAGE - 1) & ~(PAGE - 1U);
    if (uniform_pages > batch->bytes - INSTRUCTIONS - PAGE) {
        return false;
    }
    state->instruction_bytes = batch->bytes - INSTRUCTIONS - uniform_pages;

    unsigned offset = batch->bytes - uniform_pages;
    for (unsigned stage = 0; stage < 2; ++stage) {
        unsigned bytes = state->padded_bytes[stage];
        if (bytes && !encodeIntelConstantSurface(batch->address + offset, bytes, mocs, state->descriptor[stage])) {
            return false;
        }
        state->offset[stage] = offset;
        offset += bytes;
    }
    return true;
}

static void uploadConstants(const struct ConstantState* state, const struct IntelOffscreenBatch* b)
{
    const unsigned descriptor_offset[] = {VS_CONST_SURFACE, PS_CONST_SURFACE};
    for (unsigned stage = 0; stage < 2; ++stage) {
        if (!state->padded_bytes[stage]) {
            continue;
        }

        volatile uint32_t* descriptor = b->upload.cpu + (SURFACE + descriptor_offset[stage]) / 4;
        for (unsigned i = 0; i < 16; ++i) {
            descriptor[i] = state->descriptor[stage][i];
        }
        volatile uint32_t* words = b->upload.cpu + state->offset[stage] / 4;
        unsigned count = b->constants->words[stage];
        for (unsigned i = 0; i < count; ++i) {
            words[i] = intelGpuWord(b->constants->data[stage][i]);
        }
        for (unsigned i = count; i < state->padded_bytes[stage] / 4; ++i) {
            words[i] = 0;
        }
    }

    if (state->padded_bytes[0]) {
        b->upload.cpu[(SURFACE + VS_CONST_TABLE) / 4] = intelGpuWord(VS_CONST_SURFACE);
    }
}

static bool contains(const struct IntelRcsMapping* map, uint64_t address, uint64_t bytes)
{
    return bytes && bytes <= map->bytes && address >= map->address && address - map->address <= map->bytes - bytes;
}

static uint32_t* pipeControl(uint32_t* w, uint32_t flags, uint64_t scratch)
{
    w[0] = intelGpuWord(0x7a000004);
    w[1] = intelGpuWord(flags);
    w[2] = intelGpuWord((uint32_t)scratch);
    w[3] = intelGpuWord(scratch >> 32);
    w[4] = 0;
    w[5] = 0;
    return w + 6;
}

static void heapBase(uint32_t* words, uint64_t va, unsigned mocs)
{
    words[0] = intelGpuWord((uint32_t)va | mocs << 5 | 1);
    words[1] = intelGpuWord(va >> 32);
}

static uint32_t* selectHeaps(uint32_t* w, const struct IntelRcsMapping* batch, unsigned instruction_bytes, unsigned mocs, uint64_t scratch)
{
    /* Kaby Lake PRM vol. 2a, PIPELINE_SELECT and STATE_BASE_ADDRESS.
     * Complete writes first, then invalidate read caches before selecting 3D. */
    w = pipeControl(w, 0x00101021, 0);
    w = pipeControl(w, 0x00000c0c, 0);
    *w++ = intelGpuWord(0x69040300);
    w = pipeControl(w, 0x00105021, scratch);

    w[0] = intelGpuWord(0x61010011);
    heapBase(w + 1, 0, mocs);
    w[3] = intelGpuWord(mocs << 17);
    heapBase(w + 4, batch->address + SURFACE, mocs);
    heapBase(w + 6, batch->address + DYNAMIC, mocs);
    heapBase(w + 8, 0, mocs);
    heapBase(w + 10, batch->address + INSTRUCTIONS, mocs);
    w[12] = intelGpuWord(1);
    w[13] = intelGpuWord(PAGE | 1);
    w[14] = intelGpuWord(1);
    w[15] = intelGpuWord(instruction_bytes | 1);
    w[16] = intelGpuWord(mocs << 5); /* Required MOCS even when bindless state stays disabled. */
    w[17] = w[18] = 0;
    w = pipeControl(w + 19, 0x0010440c, scratch);

    /* KBL VF invalidate requires a null PIPE_CONTROL immediately before it
     * and a post-sync operation. Invalidate instructions for reused EU VAs. */
    w = pipeControl(w, 0, 0);
    return pipeControl(w, 0x00104810, scratch);
}

static uint32_t* nullDepth(uint32_t* w, unsigned mocs)
{
    w[0] = intelGpuWord(0x78050006); /* DEPTH_BUFFER, SURFTYPE_NULL */
    w[1] = intelGpuWord(0xe0040000);
    w[5] = intelGpuWord(mocs << 1);
    w[8] = intelGpuWord(0x78060003); /* STENCIL_BUFFER disabled */
    w[9] = intelGpuWord(mocs << 23);
    w[13] = intelGpuWord(0x78070003); /* HIER_DEPTH_BUFFER disabled */
    w[14] = intelGpuWord(mocs << 26);
    w[18] = intelGpuWord(0x78040001); /* CLEAR_PARAMS invalid */
    return w + 21;
}

size_t encodeIntelOffscreenDraw(const struct IntelRcsQueue* queue,
    const struct IntelOffscreenBatch* b, const struct IntelRenderSurface* target, const struct IntelVertexDraw* draw,
    const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits, bool flip_y)
{
    if (!queue || queue->blitter || queue->initial_state != INTEL_CONTEXT_SAVED || !queue->pinned || !queue->enabled || !queue->storage.cpu || !queue->mappings ||
        !b || !draw || !target || !limits || !program ||
        (program->reflected && draw->element_count != program->vertex_element_count) ||
        b->batch >= queue->mapping_count || b->vertices >= queue->mapping_count || b->target >= queue->mapping_count ||
        b->texture_count != program->texture_count || b->texture_count > 16 ||
        (b->texture_count && !b->textures) || b->sync >= queue->mapping_count || b->batch == queue->state_mapping || b->vertices == queue->state_mapping ||
        b->batch == b->vertices || b->sync == b->target) {
        return 0;
    }

    const struct IntelRcsMapping* batch = &queue->mappings[b->batch];
    const struct IntelRcsMapping* vertices = &queue->mappings[b->vertices];
    const struct IntelRcsMapping* color = &queue->mappings[b->target];
    const struct IntelRcsMapping* sync = &queue->mappings[b->sync];
    if (batch->writable || vertices->writable || !sync->writable || !color->writable ||
        batch->bytes < INSTRUCTIONS + PAGE || sync->bytes < PAGE || b->upload.physical != batch->physical ||
        b->upload.bytes < batch->bytes || !b->upload.cpu || ((uintptr_t)b->upload.cpu & 3) ||
        (b->upload.ggtt & (PAGE - 1)) || (uint64_t)b->upload.ggtt + batch->bytes > (UINT64_C(1) << 32) ||
        !contains(color, target->gpu_address, target->allocation_size) ||
        !contains(vertices, draw->address, draw->size) || draw->x1 > target->width || draw->y1 > target->height ||
        limits->mocs_index != queue->uncached_mocs || limits->start < 32768 ||
        (uint64_t)limits->start + limits->size > 384 * 1024 ||
        draw->mocs_index != limits->mocs_index || target->mocs_index != limits->mocs_index) {
        return 0;
    }

    struct IntelOffscreenState state;
    if (!encodeIntelOffscreenTarget(
            target, draw->x0, draw->y0, draw->x1 - draw->x0, draw->y1 - draw->y0, flip_y, 0, 0, &state)) {
        return 0;
    }

    struct ConstantState constants;
    if (!prepareConstants(&constants, batch, b->constants, program, limits->mocs_index)) {
        return 0;
    }

    /* Color stays at SURFACE + 0. Sampled views and the PS binding table
     * occupy the next region. The PS constant surface follows the textures
     * in that table, while the VS has its own table with just the UBO. */
    uint32_t views[16 * 16 + 18], samplers[16 * 4], pointers[4];
    struct IntelTextureHeap view_heap = {(uint8_t*)views, 128, sizeof(views)};
    struct IntelTextureHeap sampler_heap = {(uint8_t*)samplers, 256, sizeof(samplers)};
    if (b->texture_count) {
        for (unsigned i = 0; i < b->texture_count; ++i) {
            unsigned map = b->textures[i].mapping;
            if (map == b->batch || map == queue->state_mapping) {
                return 0;
            }
        }
        if (!encodeIntelTextureBindings(b->textures, b->texture_count, queue->mappings, queue->mapping_count,
                limits->mocs_index, 0, view_heap, sampler_heap, pointers)) {
            return 0;
        }
    }

    if (constants.padded_bytes[1] && !b->texture_count) {
        views[0] = 0;
        pointers[0] = intelGpuWord(0x782a0000);
        pointers[1] = intelGpuWord(view_heap.offset);
    }
    unsigned view_words = b->texture_count * 16 + b->texture_count + 1;
    if (constants.padded_bytes[1]) {
        views[view_words++] = intelGpuWord(PS_CONST_SURFACE);
    }
    bool use_ps_table = b->texture_count || constants.padded_bytes[1];

    /* At most 60 words of selection/flushes, 134 shader, 14 pointers, 9 sample-pattern, 21
     * depth, 183 vertex, and one terminator. Validate vertices before any
     * write to the card allocation, including the shader upload. */
    uint32_t words[432] = {0};
    uint32_t* w = selectHeaps(words, batch, constants.instruction_bytes, limits->mocs_index, sync->address);
    uint32_t* shader = w;
    const size_t stages = INTEL_COLOR_PIPELINE_WORDS;
    w += stages;
    if (constants.padded_bytes[0]) {
        *w++ = intelGpuWord(0x78260000); /* 3DSTATE_BINDING_TABLE_POINTERS_VS */
        *w++ = intelGpuWord(VS_CONST_TABLE);
    }
    if (use_ps_table) {
        unsigned count = b->texture_count ? 4 : 2;
        for (unsigned i = 0; i < count; ++i) {
            *w++ = pointers[i];
        }
    }
    for (unsigned i = use_ps_table ? 2 : 0; i < sizeof(state.commands) / sizeof(*state.commands); ++i) {
        *w++ = state.commands[i];
    }
    *w++ = intelGpuWord(0x780e0000); /* CC_STATE_POINTERS */
    *w++ = intelGpuWord(sizeof(state.dynamic) | 1);
    w[0] = intelGpuWord(0x791c0007); /* SAMPLE_PATTERN: sole sample at the pixel center */
    w[8] = intelGpuWord(0x00880000);
    w = nullDepth(w + 9, limits->mocs_index);
    size_t vertices_used = encodeIntelVertexDraw(draw, w, sizeof(words) / sizeof(*words) - (w - words) - 1);
    if (!vertices_used) {
        return 0;
    }
    w += vertices_used;
    *w++ = intelGpuWord(0x05000000);

    size_t instruction_bytes, stage_words;
    if (!buildIntelColorPipeline(program, limits, 0, (volatile uint8_t*)b->upload.cpu + INSTRUCTIONS,
            constants.instruction_bytes, shader, stages, &instruction_bytes, &stage_words)) {
        return 0;
    }

    for (unsigned i = 0; i < sizeof(state.surface) / sizeof(*state.surface); ++i) {
        b->upload.cpu[SURFACE / 4 + i] = state.surface[i];
    }
    for (unsigned i = 0; i < sizeof(state.dynamic) / sizeof(*state.dynamic); ++i) {
        b->upload.cpu[DYNAMIC / 4 + i] = state.dynamic[i];
    }
    if (use_ps_table) {
        for (unsigned i = 0; i < view_words; ++i) {
            b->upload.cpu[(SURFACE + view_heap.offset) / 4 + i] = views[i];
        }
        for (unsigned i = 0; i < b->texture_count * 4; ++i) {
            b->upload.cpu[(DYNAMIC + sampler_heap.offset) / 4 + i] = samplers[i];
        }
    }
    uploadConstants(&constants, b);
    /* COLOR_CALC_STATE, no alpha test or blend constants. */
    volatile uint32_t* cc = b->upload.cpu + (DYNAMIC + sizeof(state.dynamic)) / 4;
    cc[0] = intelGpuWord(1);
    for (unsigned i = 1; i < 6; ++i) {
        cc[i] = 0;
    }
    for (unsigned i = 0; i < (unsigned)(w - words); ++i) {
        b->upload.cpu[i] = words[i];
    }
    return w - words;
}

bool submitIntelOffscreenDraw(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs,
    const struct IntelOffscreenBatch* b, const struct IntelRenderSurface* target, const struct IntelVertexDraw* draw,
    const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits, bool flip_y)
{
    if (!queue || queue->pending || !regs || !regs->read || !regs->write) {
        return false;
    }

    size_t words = encodeIntelOffscreenDraw(queue, b, target, draw, program, limits, flip_y);
    return words && submitIntelRcsQueue(queue, regs, b->batch, &b->upload, 0, words * 4);
}
