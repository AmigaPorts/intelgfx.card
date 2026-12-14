/* SPDX-License-Identifier: MPL-2.0 */
#include "render_pipeline.h"
#include "render_memory.h"
#include "depth_state.h"

/* Kaby Lake PRM, vol. 2a and vol. 7: URB allocations, VS/PS dispatch,
 * variable pixel dispatch's KSP selection, setup barycentrics and raster.
 * Each trusted, linked EU stage starts at a 64-byte instruction boundary. */
static bool validKernel(const struct IntelEuKernel* k, unsigned grf_limit)
{
    return k->code && k->size && !(k->size & 7) && k->first_grf < grf_limit;
}

static uint32_t* packet(uint32_t* dst, uint32_t opcode, unsigned count)
{
    dst[0] = intelGpuWord((opcode << 16) | (count - 2));
    for (unsigned i = 1; i < count; ++i) {
        dst[i] = 0;
    }
    return dst + count;
}

static void offsetWords(uint32_t* dest, uint64_t offset)
{
    dest[0] = intelGpuWord((uint32_t)offset);
    dest[1] = intelGpuWord((uint32_t)(offset >> 32));
}

static bool optionalKernel(const struct IntelEuKernel* k)
{
    return validKernel(k, 128) || (!k->code && !k->size && !k->first_grf);
}

struct IntelKernelLayout {
    uint64_t bytes, offsets[3];
};

static struct IntelKernelLayout kernelLayout(const struct IntelLinkedColor* program)
{
    struct IntelKernelLayout layout = {0};
    const struct IntelEuKernel* kernels[] = {&program->vs, &program->ps8, &program->ps16};
    for (unsigned i = 0; i < 3; ++i) {
        if (kernels[i]->size) {
            layout.offsets[i] = (layout.bytes + 63) & ~UINT64_C(63);
            layout.bytes = layout.offsets[i] + kernels[i]->size;
        }
    }

    /* GPU instruction fetch can reach the remainder of the final cache line. */
    layout.bytes = (layout.bytes + 63) & ~UINT64_C(63);
    return layout;
}

size_t sizeIntelProgramInstructions(const struct IntelLinkedColor* program)
{
    if (!program || !validKernel(&program->vs, 32) || !optionalKernel(&program->ps8) ||
        !optionalKernel(&program->ps16) || (!program->ps8.size && !program->ps16.size)) {
        return 0;
    }

    uint64_t bytes = kernelLayout(program).bytes;
    return bytes <= SIZE_MAX ? (size_t)bytes : 0;
}

static void writeProgramInstructions(const struct IntelLinkedColor* program, const struct IntelKernelLayout* layout,
    volatile uint32_t* instructions)
{
    const struct IntelEuKernel* kernels[] = {&program->vs, &program->ps8, &program->ps16};
    size_t written = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const struct IntelEuKernel* kernel = kernels[i];
        if (!kernel->size) {
            continue;
        }

        size_t start = (size_t)layout->offsets[i] / sizeof(uint32_t);
        while (written < start) {
            instructions[written++] = 0;
        }

        for (size_t j = 0; j < kernel->size; j += sizeof(uint32_t)) {
            uint32_t word;
            __builtin_memcpy(&word, kernel->code + j, sizeof(word));
            instructions[written++] = word;
        }
    }

    size_t end = (size_t)layout->bytes / sizeof(uint32_t);
    while (written < end) {
        instructions[written++] = 0;
    }
}

bool uploadIntelProgramInstructions(const struct IntelLinkedColor* program, volatile uint32_t* instructions,
    size_t capacity)
{
    size_t bytes = sizeIntelProgramInstructions(program);
    if (!instructions || !bytes || bytes > capacity) {
        return false;
    }

    struct IntelKernelLayout layout = kernelLayout(program);
    writeProgramInstructions(program, &layout, instructions);
    return true;
}

bool buildIntelRasterPipeline(const struct IntelLinkedColor* p, const struct IntelUrbLimits* l,
    uint64_t heap_offset, volatile uint32_t* instructions, size_t instruction_capacity,
    uint32_t* words, size_t word_capacity, size_t* instruction_bytes, size_t* word_count, const struct IntelRasterOptions* raster,
    unsigned vertex_elements, bool upload_instructions)
{
    uint32_t depth[4];
    if (raster && !encodeIntelDepthState(&raster->tests, depth, 4)) {
        return false;
    }

    /* VS+PS only, all other programmable stages explicitly disabled. */
    enum { WORDS = 8+22+9+9+4+11+10+5+4+4+5+6+11+2+12+2+2+4+2+2 };
    _Static_assert(WORDS == INTEL_COLOR_PIPELINE_WORDS, "Gen9 linked stage length");
    if (!p || !l || (upload_instructions && !instructions) || !words || !instruction_bytes || !word_count ||
        word_capacity < WORDS ||
        (heap_offset & 63) || heap_offset >= (UINT64_C(1) << 47) || !validKernel(&p->vs, 32) ||
        !optionalKernel(&p->ps8) || !optionalKernel(&p->ps16) || (!p->ps8.size && !p->ps16.size) ||
        p->texture_count > 16 || p->vs_read_length > 63 || p->vs_read_offset > 63 || p->vue_slots < 2 ||
        (!p->input_count && (p->first_pair || p->barycentric_modes)) || p->input_count > 16 || (p->flat_inputs >> p->input_count) ||
        (p->barycentric_modes & ~63U) || p->first_pair > 63 || (l->start & 8191) || l->start / 8192 > 127 ||
        !l->size || !l->min_entries || l->max_entries < l->min_entries ||
        !l->vs_threads || l->vs_threads > 512 || !l->ps_threads_per_psd || l->ps_threads_per_psd > 512 ||
        !l->mocs_index || l->mocs_index > 63) {
        return false;
    }

    unsigned max_source = 0;
    for (unsigned i = 0; i < p->input_count; ++i) {
        if (p->source[i] > 31 || 2U * p->first_pair + p->source[i] >= p->vue_slots) {
            return false;
        }
        if (p->source[i] > max_source) {
            max_source = p->source[i];
        }
    }

    /* VF writes 16 bytes per element. VS reads and rewrites that same URB
     * entry. KBL PRM 3DSTATE_URB_VS requires room for both layouts. */
    unsigned slots = p->vue_slots;
    if (vertex_elements > 32) {
        return false;
    }
    if (vertex_elements > slots) {
        slots = vertex_elements;
    }
    if (p->vs_read_length) {
        unsigned read_slots = 2U * (p->vs_read_offset + p->vs_read_length);
        if (read_slots > slots) {
            slots = read_slots;
        }
    }
    unsigned entry_rows = (slots + 3U) / 4U;
    unsigned entries = l->size / (entry_rows * 64);
    if (entries > l->max_entries) {
        entries = l->max_entries;
    }
    entries &= ~7U;
    if (entries < l->min_entries || (uint64_t)l->start + l->size > 1024U * 1024) {
        return false;
    }

    const struct IntelEuKernel* kernels[] = {&p->vs, &p->ps8, &p->ps16};
    const struct IntelKernelLayout layout = kernelLayout(p);
    if (layout.bytes > instruction_capacity || layout.bytes > (UINT64_C(1) << 47) - heap_offset) {
        return false;
    }

    if (upload_instructions) {
        writeProgramInstructions(p, &layout, instructions);
    }

    uint32_t* w = words;
    unsigned start_8k = l->start / 8192;
    for (unsigned stage = 0; stage < 4; ++stage) {
        uint32_t* next = packet(w, 0x7830 + stage, 2); /* URB_VS/HS/DS/GS */
        uint32_t allocation = start_8k << 25;
        if (!stage) {
            allocation |= ((entry_rows - 1) << 16) | entries;
        }
        w[1] = intelGpuWord(allocation);
        w = next;
    }

    for (unsigned i = 0; i < 2; ++i) {
        uint32_t* next = packet(w, i ? 0x7817 : 0x7815, 11); /* CONSTANT_PS/VS */
        w[0] |= intelGpuWord((uint32_t)l->mocs_index << 9);
        w = next;
    }

    uint32_t* next = packet(w, 0x7810, 9); /* VS */
    offsetWords(w + 1, heap_offset);
    w[3] = intelGpuWord((p->uniform_words[0] != 0) << 18);
    w[6] = intelGpuWord((uint32_t)p->vs.first_grf << 20 | (unsigned)p->vs_read_length << 11 |
        (unsigned)p->vs_read_offset << 4);
    w[7] = intelGpuWord((uint32_t)(l->vs_threads - 1) << 23 | (1U << 10) | 5U);
    w = packet(next, 0x781b, 9);   /* HS disabled */
    w = packet(w, 0x781c, 4);      /* TE disabled */
    w = packet(w, 0x781d, 11);     /* DS disabled */
    w = packet(w, 0x7811, 10);     /* GS disabled */
    w = packet(w, 0x781e, 5);      /* STREAMOUT disabled */

    next = packet(w, 0x7812, 4); /* CLIP: normal GL canonical volume and guardband, provoking last vertex */
    w[1] = intelGpuWord(0x00060400);
    w[2] = intelGpuWord(0x94000026);
    w[3] = intelGpuWord(0x0003ffe0);
    w = next;
    next = packet(w, 0x7813, 4); /* SF: viewport transform, 8 subpixel bits, width 1 */
    w[1] = intelGpuWord(0x00080402);
    w[3] = intelGpuWord(0x4c004808);
    w = next;
    next = packet(w, 0x7850, 5); /* RASTER: scissor, near/far clip, solid fill and face orientation. */
    /* Gen9 CULLMODE is BOTH=0, NONE=1, FRONT=2, BACK=3. */
    unsigned cull = 1;
    if (raster && raster->cull_front) {
        cull = raster->cull_back ? 0 : 2;
    } else if (raster && raster->cull_back) {
        cull = 3;
    }
    uint32_t raster_flags = 0x04000003U | (cull << 16) | (raster && raster->front_ccw ? 1U << 21 : 0U);
    if (raster && raster->depth_bias) {
        union { float value; uint32_t bits; } constant, scale;
        constant.value = raster->depth_offset_constant;
        scale.value = raster->depth_offset_scale;

        raster_flags |= 1U << 9; // Global Depth Offset Enable Solid
        w[2] = intelGpuWord(constant.bits);
        w[3] = intelGpuWord(scale.bits);
    }
    w[1] = intelGpuWord(raster_flags);
    w = next;

    next = packet(w, 0x781f, 6); /* SBE: source span in VUE pairs, explicit input assignment */
    w[1] = intelGpuWord(0x30300000U | (unsigned)(p->input_count ? p->input_count : 1) << 22 |
        (max_source / 2 + 1) << 11 | (unsigned)p->first_pair << 5);
    w[3] = intelGpuWord(p->flat_inputs);
    w[4] = w[5] = UINT32_MAX; /* Full vec4 inputs */
    w = next;
    next = packet(w, 0x7851, 11); /* SBE_SWIZ: two 16-bit source selectors per dword */
    for (unsigned i = 0; i < p->input_count; ++i) {
        w[1 + i / 2] |= intelGpuWord((uint32_t)p->source[i] << (16 * (i % 2)));
    }
    w = next;
    next = packet(w, 0x7814, 2); /* WM: request barycentrics expected by the compiled shader */
    w[1] = intelGpuWord(0x80000044U | (unsigned)p->barycentric_modes << 11 |
        (p->kills_pixel ? 1U << 20 : 0U));
    w = next;

    unsigned k0 = p->ps8.size ? 1 : 2;
    unsigned k2 = p->ps8.size && p->ps16.size ? 2 : k0;
    next = packet(w, 0x7820, 12); /* PS: color attachment BTI 0 */
    offsetWords(w + 1, heap_offset + layout.offsets[k0]);
    w[3] = intelGpuWord(((1U + p->texture_count + (p->uniform_words[1] != 0)) << 18) | (p->vector_mask ? 1U << 30 : 0U));
    w[6] = intelGpuWord((uint32_t)(l->ps_threads_per_psd - 1) << 23 |
        (p->ps8.size ? 1U : 0U) | (p->ps16.size ? 2U : 0U));
    w[7] = intelGpuWord((uint32_t)kernels[k0]->first_grf << 16 |
        (p->ps8.size && p->ps16.size ? kernels[k2]->first_grf : 0U));
    offsetWords(w + 8, heap_offset + layout.offsets[k0]);
    offsetWords(w + 10, heap_offset + layout.offsets[k2]);
    w = next;
    next = packet(w, 0x784f, 2); /* PS_EXTRA: valid, attributes, optional shader discard */
    w[1] = intelGpuWord((1U << 31) | (p->input_count ? 1U << 8 : 0U) |
        (p->kills_pixel ? 1U << 28 : 0U) | (p->source_depth ? 1U << 24 : 0U) |
        (p->source_w ? 1U << 23 : 0U));
    w = next;
    next = packet(w, 0x784d, 2); /* PS_BLEND shares factors with BLEND_STATE_ENTRY. */
    uint32_t ps_blend = !raster || raster->color_mask ? 1U << 30 : 0;
    if (raster) {
        ps_blend |= raster->blend.ps;
    }
    w[1] = intelGpuWord(ps_blend);
    w = next;
    next = packet(w, 0x784e, 4); /* WM_DEPTH_STENCIL: all tests and writes off */
    if (raster) {
        for (unsigned i = 0; i < 4; ++i) {
            w[i] = depth[i];
        }
    } else {
        w[1] = intelGpuWord(0x00100120);
    }
    w = packet(next, 0x780d, 2); /* MULTISAMPLE: one sample */
    next = packet(w, 0x7818, 2);
    w[1] = intelGpuWord(0xffff);

    *instruction_bytes = (size_t)layout.bytes;
    *word_count = next - words;
    return true;
}

bool buildIntelColorPipeline(const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits,
    uint64_t heap_offset, volatile uint32_t* instructions, size_t instruction_capacity,
    uint32_t* words, size_t word_capacity, size_t* instruction_bytes, size_t* word_count)
{
    return buildIntelRasterPipeline(program, limits, heap_offset, instructions, instruction_capacity,
        words, word_capacity, instruction_bytes, word_count, NULL, program ? program->vertex_element_count : 0, true);
}
