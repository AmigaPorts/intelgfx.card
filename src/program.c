/* SPDX-License-Identifier: MPL-2.0 */
#include <intelgfx/program.h>

static unsigned countLocations(uint32_t mask)
{
    unsigned count = 0;
    while (mask) {
        mask &= mask - 1;
        ++count;
    }
    return count;
}

static unsigned attributeColumns(uint32_t type)
{
    switch (type) {
    case 0x8b5a: /* FLOAT_MAT2 */
    case 0x8b65: /* FLOAT_MAT2x3 */
    case 0x8b66: /* FLOAT_MAT2x4 */
        return 2;
    case 0x8b5b: /* FLOAT_MAT3 */
    case 0x8b67: /* FLOAT_MAT3x2 */
    case 0x8b68: /* FLOAT_MAT3x4 */
        return 3;
    case 0x8b5c: /* FLOAT_MAT4 */
    case 0x8b69: /* FLOAT_MAT4x2 */
    case 0x8b6a: /* FLOAT_MAT4x3 */
        return 4;
    default:
        return 1;
    }
}

static bool readReflection(const uint8_t* data, const uint8_t* records, size_t bytes,
    struct IntelProgramReflection* reflection)
{
    uint32_t count = intelProgramRead32(data + 48);
    uint32_t name_bytes = intelProgramRead32(data + 52);
    uint32_t mask = intelProgramRead32(data + 56);
    if (count > INTEL_PROGRAM_MAX_SYMBOLS || name_bytes > INTEL_PROGRAM_MAX_NAMES ||
        mask >> INTEL_PROGRAM_MAX_ATTRIBUTES || bytes != count * INTEL_PROGRAM_SYMBOL_BYTES + name_bytes) {
        return false;
    }

    const char* names = (const char*)records + count * INTEL_PROGRAM_SYMBOL_BYTES;
    unsigned uniform_bytes[] = {4U * (data[44] | (unsigned)data[45] << 8),
        4U * (data[46] | (unsigned)data[47] << 8)};
    unsigned offset = 0;
    uint32_t locations = 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t* record = records + i * INTEL_PROGRAM_SYMBOL_BYTES;
        uint32_t kind = intelProgramRead32(record);
        uint32_t type = intelProgramRead32(record + 8);
        uint32_t array_size = intelProgramRead32(record + 12);
        uint32_t location = intelProgramRead32(record + 16);
        uint32_t vs = intelProgramRead32(record + 20);
        uint32_t ps = intelProgramRead32(record + 24);
        if (intelProgramRead32(record + 4) != offset || offset >= name_bytes || !names[offset] ||
            !type || type > UINT16_MAX || !array_size || array_size > UINT16_MAX) {
            return false;
        }

        do {
            ++offset;
        } while (offset < name_bytes && names[offset]);
        if (offset == name_bytes) {
            return false;
        }
        ++offset;

        switch (kind) {
        case INTEL_PROGRAM_ATTRIBUTE: {
            unsigned slots = attributeColumns(type) * array_size;
            if (location >= INTEL_PROGRAM_MAX_ATTRIBUTES || slots > INTEL_PROGRAM_MAX_ATTRIBUTES - location ||
                ps != UINT32_MAX) {
                return false;
            }

            uint32_t range = ((1U << slots) - 1) << location;
            uint32_t packed = mask & range ? countLocations(mask & ((1U << location) - 1)) : UINT32_MAX;
            if ((locations & range) || vs != packed) {
                return false;
            }

            locations |= range;
            break;
        }
        case INTEL_PROGRAM_UNIFORM:
            if (location > UINT16_MAX || array_size - 1 > UINT16_MAX - location ||
                (vs != UINT32_MAX && ((vs & 15) || vs >= uniform_bytes[0])) ||
                (ps != UINT32_MAX && ((ps & 15) || ps >= uniform_bytes[1]))) {
                return false;
            }
            break;
        case INTEL_PROGRAM_SAMPLER:
            if (location > UINT16_MAX || array_size - 1 > UINT16_MAX - location || vs != UINT32_MAX ||
                (ps != UINT32_MAX && (ps >= data[24] || array_size > INTEL_PROGRAM_MAX_SAMPLERS - ps))) {
                return false;
            }
            break;
        default:
            return false;
        }
    }

    if (offset != name_bytes || (mask & ~locations)) {
        return false;
    }

    *reflection = (struct IntelProgramReflection){records, names, count, mask};
    return true;
}

bool getIntelProgramSymbol(const struct IntelProgramReflection* reflection, uint32_t index,
    struct IntelProgramSymbol* symbol)
{
    if (!reflection || !symbol || index >= reflection->count) {
        return false;
    }

    const uint8_t* record = reflection->records + index * INTEL_PROGRAM_SYMBOL_BYTES;
    *symbol = (struct IntelProgramSymbol){
        .name = reflection->names + intelProgramRead32(record + 4),
        .kind = intelProgramRead32(record),
        .type = intelProgramRead32(record + 8),
        .array_size = intelProgramRead32(record + 12),
        .location = intelProgramRead32(record + 16),
        .placement = {intelProgramRead32(record + 20), intelProgramRead32(record + 24)},
    };
    return true;
}

bool readIntelReflectedProgram(const uint8_t* data, size_t bytes, struct IntelLinkedColor* program,
    struct IntelProgramReflection* reflection)
{
    if (!data || !program || bytes < INTEL_PROGRAM_HEADER ||
        data[0] != 'I' || data[1] != 'G' || data[2] != 'P' || data[3] < 1 || data[3] > 3 ||
        (data[3] == 1 && intelProgramRead32(data + 44))) {
        return false;
    }

    bool reflected = data[3] == 3;
    unsigned header_bytes = reflected ? INTEL_PROGRAM_REFLECTION_HEADER : INTEL_PROGRAM_HEADER;
    if (bytes < header_bytes || (!reflected && bytes > INTEL_PROGRAM_LIMIT)) {
        return false;
    }

    unsigned code_bytes = 0;
    unsigned heap_bytes = 0;
    struct IntelEuKernel stages[3];
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t length = intelProgramRead32(data + 4 + 4 * i);
        unsigned grf = data[16 + i];
        if (length > INTEL_PROGRAM_HEAP - code_bytes || length > bytes - header_bytes - code_bytes || (length & 7) ||
            grf >= (i ? 128U : 32U) || (!length && grf)) {
            return false;
        }

        stages[i] = (struct IntelEuKernel){
            length ? data + header_bytes + code_bytes : NULL, length, grf
        };
        code_bytes += length;
        heap_bytes += (length + 63) & ~63U;
    }

    unsigned vs_words = data[44] | (unsigned)data[45] << 8;
    unsigned ps_words = data[46] | (unsigned)data[47] << 8;
    unsigned varyings = data[22];
    unsigned flags = data[25];
    unsigned flat = data[26] | (unsigned)data[27] << 8;
    if ((!reflected && code_bytes != bytes - header_bytes) || heap_bytes > INTEL_PROGRAM_HEAP ||
        !stages[0].size || (!stages[1].size && !stages[2].size) ||
        data[19] > 63 || data[20] < 2 || data[21] > 63 || varyings > 16 ||
        (!varyings && (data[21] || data[23])) || (flat >> varyings) ||
        data[23] > 63 || data[24] > 16 || (flags & ~INTEL_PROGRAM_FLAGS) ||
        vs_words > INTEL_PROGRAM_MAX_UNIFORM_WORDS || ps_words > INTEL_PROGRAM_MAX_UNIFORM_WORDS) {
        return false;
    }

    struct IntelProgramReflection decoded = {0};
    if (reflected && !readReflection(data, data + header_bytes + code_bytes,
            bytes - header_bytes - code_bytes, &decoded)) {
        return false;
    }

    for (unsigned i = 0; i < 16; ++i) {
        unsigned source = data[28 + i];
        if (i < varyings ? source > 31 || 2U * data[21] + source >= data[20] : source != 0) {
            return false;
        }
    }

    *program = (struct IntelLinkedColor){
        .vs = stages[0], .ps8 = stages[1], .ps16 = stages[2],
        .vs_read_length = data[19], .vue_slots = data[20], .first_pair = data[21],
        .input_count = varyings, .flat_inputs = flat, .barycentric_modes = data[23],
        .uniform_words = {vs_words, ps_words},
        .texture_count = data[24], .kills_pixel = (flags & INTEL_PROGRAM_KILL) != 0,
        .vector_mask = (flags & INTEL_PROGRAM_VMASK) != 0,
        .source_depth = (flags & INTEL_PROGRAM_SOURCE_DEPTH) != 0,
        .source_w = (flags & INTEL_PROGRAM_SOURCE_W) != 0,
        .attribute_mask = decoded.attribute_mask, .vertex_element_count = countLocations(decoded.attribute_mask),
        .reflected = reflected,
    };
    for (unsigned i = 0; i < varyings; ++i) {
        program->source[i] = data[28 + i];
    }
    if (reflection) {
        *reflection = decoded;
    }
    return true;
}

bool readIntelProgram(const uint8_t* data, size_t bytes, struct IntelLinkedColor* program)
{
    return readIntelReflectedProgram(data, bytes, program, NULL);
}
