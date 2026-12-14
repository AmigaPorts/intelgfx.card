/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <intelgfx/program.h>

/* Linked Gen9 SIMD8 VS and any combination of SIMD8/16 PS. EU binary bytes
 * are already little-endian. The instruction heap base is programmed by the
 * engine owner. This color pipeline accepts ordinary VUE output, one RT and
 * no scratch, sampler, push constants or instruction relocations. */
#define INTEL_COLOR_PIPELINE_WORDS 134U

struct IntelUrbLimits {
    uint32_t start, size;             /* Reserved VS partition, in bytes */
    uint16_t min_entries, max_entries, vs_threads, ps_threads_per_psd;
    uint8_t mocs_index;
};

/* Build paired shader uploads and render commands. The caller owns disjoint
 * CPU buffers and the matching word-aligned GPU instruction allocation.
 * On failure both outputs remain untouched. Heap offset is relative to instruction base.
 * No global state-base, L3/MOCS or display programming is performed. */
bool buildIntelColorPipeline(const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits,
    uint64_t heap_offset, volatile uint32_t* instructions, size_t instruction_capacity,
    uint32_t* words, size_t word_capacity, size_t* instruction_bytes, size_t* word_count);

size_t sizeIntelProgramInstructions(const struct IntelLinkedColor* program);
bool uploadIntelProgramInstructions(const struct IntelLinkedColor* program, volatile uint32_t* instructions,
    size_t capacity);

struct IntelRasterOptions;
bool buildIntelRasterPipeline(const struct IntelLinkedColor* program, const struct IntelUrbLimits* limits,
    uint64_t heap_offset, volatile uint32_t* instructions, size_t instruction_capacity,
    uint32_t* words, size_t word_capacity, size_t* instruction_bytes, size_t* word_count,
    const struct IntelRasterOptions* raster, unsigned vertex_elements, bool upload_instructions);
