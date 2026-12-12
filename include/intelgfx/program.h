/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    INTEL_PROGRAM_HEADER = 48,
    INTEL_PROGRAM_HEAP = 8192,
    INTEL_PROGRAM_MAX_UNIFORM_WORDS = 16384,
    INTEL_PROGRAM_LIMIT = INTEL_PROGRAM_HEADER + INTEL_PROGRAM_HEAP,
    INTEL_PROGRAM_REFLECTION_HEADER = 60,
    INTEL_PROGRAM_SYMBOL_BYTES = 28,
    INTEL_PROGRAM_MAX_SYMBOLS = 1024,
    INTEL_PROGRAM_MAX_NAMES = 65536,
    INTEL_PROGRAM_MAX_ATTRIBUTES = 16,
    INTEL_PROGRAM_MAX_SAMPLERS = 16,
};

/* Private compiler output. Integers and EU code are little endian.
 * The three instruction sizes at 4/8/12 describe VS, PS8 and PS16.
 * Bytes 16-18 are dispatch GRFs. 19-25 describe the VS read length,
 * VUE slots, SBE read offset/count, barycentrics, textures and PS flags.
 * 26-27 contain the flat-input mask, followed by sixteen SBE sources.
 * 44-47 hold two little-endian uint16 counts for the default VS/PS
 * constant words in version 2. Version 1 requires those bytes to be zero.
 * In version 3 bytes 48-59 describe the symbol count, name table size
 * and active hardware input mask in GLES location order. Code follows
 * in stage order without wire padding, then the symbol records and names.
 * Each record has seven words: kind, name offset, GL type, array size,
 * GL location, and the vertex and fragment placements. Uniform placements
 * are byte offsets, samplers and attributes are slot indices.
 * UINT32_MAX means there is no placement in that stage. */
enum {
    INTEL_PROGRAM_ATTRIBUTE = 1,
    INTEL_PROGRAM_UNIFORM = 2,
    INTEL_PROGRAM_SAMPLER = 3,
};

enum {
    INTEL_PROGRAM_KILL = 1U << 0,
    INTEL_PROGRAM_VMASK = 1U << 1,
    INTEL_PROGRAM_SOURCE_DEPTH = 1U << 2,
    INTEL_PROGRAM_SOURCE_W = 1U << 3,
    INTEL_PROGRAM_FLAGS = 15,
};

static inline uint32_t intelProgramRead32(const uint8_t* src)
{
    return (uint32_t)src[0] | (uint32_t)src[1] << 8 |
        (uint32_t)src[2] << 16 | (uint32_t)src[3] << 24;
}

static inline void intelProgramWrite32(uint8_t* dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

struct IntelEuKernel {
    const uint8_t* code;
    uint32_t size;
    uint8_t first_grf;
};

struct IntelLinkedColor {
    struct IntelEuKernel vs, ps8, ps16;
    uint8_t vs_read_offset, vs_read_length; /* Pairs of input vec4 slots */
    uint8_t vue_slots;                      /* Includes header + position */
    uint8_t first_pair, input_count;        /* Fragment inputs are VUE slots */
    uint8_t source[16];                     /* Relative to 2 * first_pair */
    uint16_t flat_inputs;
    uint8_t barycentric_modes;
    bool kills_pixel, vector_mask, source_depth, source_w;
    uint8_t texture_count;
    uint16_t uniform_words[2]; /* VS/PS default uniforms in native dwords */
    uint16_t attribute_mask;  /* GLES locations, packed in ascending order */
    uint8_t vertex_element_count;
    bool reflected;
};

struct IntelProgramReflection {
    const uint8_t* records;
    const char* names;
    uint32_t count;
    uint16_t attribute_mask;
};

struct IntelProgramSymbol {
    const char* name;
    uint32_t kind, type, array_size, location;
    uint32_t placement[2];
};

/* Validate the compiler's container without touching GPU memory.
 * The stages and optional reflection borrow their bytes from storage. */
bool readIntelProgram(const uint8_t* storage, size_t size, struct IntelLinkedColor* program);
bool readIntelReflectedProgram(const uint8_t* storage, size_t size, struct IntelLinkedColor* program,
    struct IntelProgramReflection* reflection);
bool getIntelProgramSymbol(const struct IntelProgramReflection* reflection, uint32_t index,
    struct IntelProgramSymbol* symbol);
