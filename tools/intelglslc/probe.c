/* SPDX-License-Identifier: MIT */
#include "brw/brw_compiler.h"
#include "brw/brw_nir.h"
#include "brw/brw_private.h"
#include "compiler/glsl/gl_nir.h"
#include "compiler/glsl/gl_nir_linker.h"
#include "compiler/glsl/glsl_parser_extras.h"
#include "compiler/glsl/linker_util.h"
#include "compiler/glsl/standalone.h"
#include "compiler/glsl/string_to_uint_map.h"
#include "dev/intel_device_info_serialize.h"
#include "gen/gen.h"
#include "main/mtypes.h"
#include "nir_builder.h"
#include "program_wire.h"
#include "program/prog_parameter.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct gl_shader_program *compileIntelShaders(struct gl_context *, unsigned, unsigned,
                                              char **, const struct nir_shader_compiler_options *);

static bool write_instructions(FILE *file, const unsigned *code, unsigned size)
{
    if (!code || !size || size % 8)
        return false;

    // Mesa's instruction stream consists of native uint64_t units.
    // The device consumes each unit least-significant byte first.
    const uint8_t *source = (const uint8_t *)code;
    for (unsigned i = 0; i < size; i += 8) {
        uint64_t word;
        memcpy(&word, source + i, sizeof(word));
        const uint8_t bytes[] = {word, word >> 8, word >> 16, word >> 24,
            word >> 32, word >> 40, word >> 48, word >> 56};
        if (fwrite(bytes, sizeof(bytes), 1, file) != 1)
            return false;
    }
    return true;
}

static bool write_code(const char *path, const unsigned *code, unsigned size)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;

    bool ok = write_instructions(file, code, size);
    return fclose(file) == 0 && ok;
}

static bool verbose;

static void trace(const char *text)
{
    if (verbose) {
        puts(text);
        fflush(stdout);
    }
}

static void describe_pipeline(const struct brw_vs_prog_data *vs,
                              const struct brw_fs_prog_data *fs)
{
    const struct intel_vue_map *map = &vs->base.vue_map;
    uint32_t first, slot_count, varying_count, primitive_id, flat;
    brw_compute_sbe_per_vertex_urb_read(map, false, false, fs, &first,
                                      &slot_count, &varying_count, &primitive_id, &flat);

    printf("VS grf=%u urb_read=%u vue_slots=%d scratch=%u relocs=%u\n",
           vs->base.base.dispatch_grf_start_reg, vs->base.urb_read_length,
           map->num_slots, vs->base.base.total_scratch, vs->base.base.num_relocs);
    printf("FS dispatch=%u%u%u grf=%u,%u,%u offset=%u,%u barycentric=%u\n",
           fs->dispatch_8, fs->dispatch_16, fs->dispatch_32,
           fs->base.dispatch_grf_start_reg, fs->dispatch_grf_start_reg_16,
           fs->dispatch_grf_start_reg_32, fs->prog_offset_16, fs->prog_offset_32,
           fs->barycentric_interp_modes);
    printf("SBE start=%u count=%u varyings=%u flat=%u scratch=%u relocs=%u\n",
           first, slot_count, varying_count, flat,
           fs->base.total_scratch, fs->base.num_relocs);
}

static unsigned uniform_slots(const struct glsl_type *type, bool bindless)
{
    return glsl_count_vec4_slots(type, false, bindless);
}

static bool lower_uniforms(nir_shader *shader, struct gl_program *prog,
                           struct gl_shader_program *linked)
{
    const struct gl_program_parameter_list *parameters = prog->Parameters;

    /* Use the parameter storage assigned by the GLSL linker. The default
     * uniforms are vec4 aligned here, as in Mesa's unpacked GL layout. */
    nir_foreach_variable_with_modes(uniform, shader, nir_var_uniform) {
        const struct glsl_type *base = glsl_without_array(uniform->type);
        if (!uniform->data.bindless && glsl_type_is_sampler(base))
            continue;

        int match = -1;
        for (unsigned i = 0; i < parameters->NumParameters; ++i) {
            if (parameters->Parameters[i].MainUniformStorageIndex ==
                uniform->data.location) {
                match = i;
                break;
            }
        }
        if (match < 0) {
            fprintf(stdout, "No linker parameter for %s\n", uniform->name);
            return false;
        }
        uniform->data.driver_location = match;
    }

    shader->num_uniforms = DIV_ROUND_UP(parameters->NumParameterValues, 4);
    nir_lower_io(shader, nir_var_uniform, uniform_slots, 0);
    nir_lower_uniforms_to_ubo(shader, false, false);
    gl_nir_lower_samplers(shader, linked);
    return true;
}

struct binding_layout {
    unsigned textures;
    unsigned buffers;
    unsigned uniform_words;
    unsigned render_targets;
};

struct reflected_symbol {
    const char *name;
    unsigned kind;
    unsigned type;
    unsigned array_size;
    unsigned location;
    uint32_t placement[2];
    bool append_array_suffix;
};

struct reflection {
    struct reflected_symbol *symbols;
    unsigned count;
    unsigned name_bytes;
    uint32_t attribute_mask;
};

static bool add_symbol(struct reflection *reflection, struct reflected_symbol symbol,
                       bool array)
{
    if (!symbol.name || reflection->count == INTEL_PROGRAM_MAX_SYMBOLS)
        return false;

    size_t length = strlen(symbol.name);
    symbol.append_array_suffix = array && (length < 3 || strcmp(symbol.name + length - 3, "[0]"));
    size_t bytes = length + 1 + (symbol.append_array_suffix ? 3 : 0);
    if (!length || bytes > INTEL_PROGRAM_MAX_NAMES - reflection->name_bytes)
        return false;

    reflection->symbols[reflection->count++] = symbol;
    reflection->name_bytes += bytes;
    return true;
}

static bool reflect_attributes(struct reflection *reflection, struct gl_shader_program *program,
                               const struct brw_vs_prog_data *vs)
{
    uint64_t inputs = vs->inputs_read >> VERT_ATTRIB_GENERIC0;
    if (vs->inputs_read != inputs << VERT_ATTRIB_GENERIC0 ||
        inputs >> INTEL_PROGRAM_MAX_ATTRIBUTES || vs->double_inputs_read ||
        vs->uses_vertexid || vs->uses_instanceid || vs->uses_firstvertex ||
        vs->uses_baseinstance || vs->uses_drawid)
        return false;

    reflection->attribute_mask = inputs;
    unsigned covered = 0;
    for (unsigned i = 0; i < program->data->NumProgramResourceList; ++i) {
        const struct gl_program_resource *resource = &program->data->ProgramResourceList[i];
        if (resource->Type != GL_PROGRAM_INPUT)
            continue;

        const struct gl_shader_variable *input = resource->Data;
        if (input->location < 0)
            continue;

        unsigned location = input->location;
        unsigned slots = glsl_count_attribute_slots(input->type, false);
        if (location >= INTEL_PROGRAM_MAX_ATTRIBUTES || !slots ||
            slots > INTEL_PROGRAM_MAX_ATTRIBUTES - location)
            return false;

        unsigned mask = ((1U << slots) - 1) << location;
        if (covered & mask)
            return false;
        covered |= mask;

        const struct glsl_type *type = glsl_without_array(input->type);
        bool array = glsl_type_is_array(input->type);
        struct reflected_symbol symbol = {
            .name = input->name.string,
            .kind = INTEL_PROGRAM_ATTRIBUTE,
            .type = type->gl_type,
            .array_size = array ? glsl_array_size(input->type) : 1,
            .location = location,
            .placement = {UINT32_MAX, UINT32_MAX},
        };
        if (inputs & mask)
            symbol.placement[0] = util_bitcount(inputs & ((1U << location) - 1));
        if (!add_symbol(reflection, symbol, array))
            return false;
    }

    return !(inputs & ~covered);
}

static bool reflect_uniforms(struct reflection *reflection, struct gl_shader_program *program,
                             const struct binding_layout *layouts[2])
{
    const mesa_shader_stage stages[] = {MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT};
    for (unsigned i = 0; i < program->data->NumUniformStorage; ++i) {
        const struct gl_uniform_storage *uniform = &program->data->UniformStorage[i];
        if (uniform->hidden || uniform->builtin || !uniform->active_shader_mask)
            continue;

        bool sampler = uniform->type->gl_type == GL_SAMPLER_2D;
        if (uniform->block_index != -1 || uniform->remap_location == UINT32_MAX ||
            (!sampler && !glsl_type_is_numeric(uniform->type) &&
             !glsl_type_is_boolean(uniform->type)))
            return false;

        struct reflected_symbol symbol = {
            .name = uniform->name.string,
            .kind = sampler ? INTEL_PROGRAM_SAMPLER : INTEL_PROGRAM_UNIFORM,
            .type = uniform->type->gl_type,
            .array_size = MAX2(uniform->array_elements, 1),
            .location = uniform->remap_location,
            .placement = {UINT32_MAX, UINT32_MAX},
        };

        for (unsigned s = 0; s < ARRAY_SIZE(stages); ++s) {
            mesa_shader_stage stage = stages[s];
            if (!(uniform->active_shader_mask & (1U << stage)))
                continue;

            if (sampler) {
                unsigned index = uniform->opaque[stage].index;
                if (!uniform->opaque[stage].active || index >= layouts[s]->textures ||
                    symbol.array_size > INTEL_PROGRAM_MAX_SAMPLERS - index)
                    return false;
                symbol.placement[s] = index;
                continue;
            }

            const struct gl_program_parameter_list *params =
                program->_LinkedShaders[stage]->Program->Parameters;
            for (unsigned p = 0; p < params->NumParameters; ++p) {
                if (params->Parameters[p].UniformStorageIndex != i)
                    continue;

                unsigned offset = params->Parameters[p].ValueOffset;
                unsigned slots = glsl_get_matrix_columns(uniform->type) * symbol.array_size;
                if (!layouts[s]->uniform_words)
                    break;
                if ((offset & 3) || offset > layouts[s]->uniform_words ||
                    slots > (layouts[s]->uniform_words - offset) / 4 ||
                    slots > params->NumParameters - p)
                    return false;

                for (unsigned n = 0; n < slots; ++n) {
                    if (params->Parameters[p + n].UniformStorageIndex != i ||
                        params->Parameters[p + n].ValueOffset != offset + 4 * n)
                        return false;
                }
                symbol.placement[s] = offset * sizeof(uint32_t);
                break;
            }
        }

        if (!add_symbol(reflection, symbol, uniform->array_elements != 0))
            return false;
    }

    return true;
}

static bool assign_bindings(nir_shader *shader, struct binding_layout *layout)
{
    nir_function_impl *main = nir_shader_get_entrypoint(shader);
    layout->render_targets = shader->info.stage == MESA_SHADER_FRAGMENT;
    nir_foreach_block(block, main) {
        nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_tex) {
                nir_tex_instr *tex = nir_instr_as_tex(instr);
                if (nir_tex_instr_src_index(tex, nir_tex_src_texture_offset) >= 0 ||
                    nir_tex_instr_src_index(tex, nir_tex_src_texture_handle) >= 0)
                    return false;
                layout->textures = MAX2(layout->textures, tex->texture_index + 1U);
            } else if (instr->type == nir_instr_type_intrinsic) {
                nir_intrinsic_instr *load = nir_instr_as_intrinsic(instr);
                if (load->intrinsic != nir_intrinsic_load_ubo)
                    continue;
                if (!nir_src_is_const(load->src[0]))
                    return false;
                layout->buffers = MAX2(layout->buffers, nir_src_as_uint(load->src[0]) + 1);
            }
        }
    }

    /* The driver supplies one table per stage. For this probe, order the
     * entries as color target, textures, then constant buffers, as Iris does.
     * Sampler indices still address the separate sampler state table. */
    unsigned buffer_base = layout->render_targets + layout->textures;
    if (buffer_base + layout->buffers > 255)
        return false;

    nir_builder builder = nir_builder_create(main);
    nir_foreach_block(block, main) {
        nir_foreach_instr_safe(instr, block) {
            if (instr->type == nir_instr_type_tex) {
                nir_instr_as_tex(instr)->texture_index += layout->render_targets;
            } else if (instr->type == nir_instr_type_intrinsic) {
                nir_intrinsic_instr *load = nir_instr_as_intrinsic(instr);
                if (load->intrinsic == nir_intrinsic_load_ubo && buffer_base) {
                    builder.cursor = nir_before_instr(instr);
                    nir_src_rewrite(&load->src[0],
                                    nir_imm_int(&builder, nir_src_as_uint(load->src[0]) + buffer_base));
                }
            }
        }
    }
    nir_progress(true, main, nir_metadata_control_flow);
    return true;
}

static bool encode_program_header(uint8_t header[INTEL_PROGRAM_HEADER],
                                  const struct brw_vs_prog_data *vs,
                                  const struct brw_fs_prog_data *fs,
                                  const struct binding_layout *vs_layout,
                                  const struct binding_layout *fs_layout)
{
    if (vs_layout->textures ||
        vs_layout->buffers > 1 || fs_layout->buffers > 1 ||
        vs_layout->uniform_words > INTEL_PROGRAM_MAX_UNIFORM_WORDS ||
        fs_layout->uniform_words > INTEL_PROGRAM_MAX_UNIFORM_WORDS ||
        fs_layout->render_targets != 1 || fs_layout->textures > 16 ||
        vs->base.base.total_scratch || fs->base.total_scratch ||
        vs->base.base.num_relocs || fs->base.num_relocs ||
        fs->computed_depth_mode || fs->computed_stencil || fs->uses_omask ||
        fs->uses_pos_offset || fs->uses_sample_offsets || fs->uses_sample_mask ||
        fs->pulls_bary || (!fs->dispatch_8 && !fs->dispatch_16))
        return false;

    for (unsigned i = 0; i < ARRAY_SIZE(fs->base.push_sizes); ++i) {
        if (vs->base.base.push_sizes[i] || fs->base.push_sizes[i])
            return false;
    }

    const struct intel_vue_map *map = &vs->base.vue_map;
    uint32_t first, slot_count, varying_count, primitive_id, flat;
    brw_compute_sbe_per_vertex_urb_read(map, false, false, fs, &first,
                                      &slot_count, &varying_count, &primitive_id, &flat);
    if (varying_count > 16 || varying_count != fs->num_varying_inputs ||
        first > 63 || (flat >> varying_count) || fs->barycentric_interp_modes > 63 ||
        vs->base.urb_read_length > 63 || map->num_slots < 2 || map->num_slots > 255)
        return false;

    unsigned fs_end = fs->dispatch_32 ? fs->prog_offset_32 : fs->base.program_size;
    unsigned split = fs->dispatch_8 && fs->dispatch_16 ? fs->prog_offset_16 : fs_end;
    if (fs_end > fs->base.program_size || split > fs_end ||
        (fs->dispatch_16 && fs->dispatch_8 && split == fs_end))
        return false;

    unsigned lengths[] = {vs->base.base.program_size,
        fs->dispatch_8 ? split : 0, fs->dispatch_16 ? fs_end - (fs->dispatch_8 ? split : 0) : 0};
    unsigned allocated = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(lengths); ++i) {
        if (lengths[i] > INTEL_PROGRAM_HEAP || (lengths[i] & 7))
            return false;
        allocated += (lengths[i] + 63) & ~63U;
        intelProgramWrite32(header + 4 + 4 * i, lengths[i]);
    }
    if (allocated > INTEL_PROGRAM_HEAP || !lengths[0] ||
        (fs->dispatch_8 && !lengths[1]) || (fs->dispatch_16 && !lengths[2]) ||
        vs->base.base.dispatch_grf_start_reg >= 32 || fs->base.dispatch_grf_start_reg >= 128 ||
        fs->dispatch_grf_start_reg_16 >= 128)
        return false;

    memcpy(header, "IGP\1", 4);
    if (vs_layout->uniform_words || fs_layout->uniform_words) {
        header[3] = 2;
        header[44] = vs_layout->uniform_words & 255;
        header[45] = vs_layout->uniform_words >> 8;
        header[46] = fs_layout->uniform_words & 255;
        header[47] = fs_layout->uniform_words >> 8;
    }
    header[16] = vs->base.base.dispatch_grf_start_reg;
    header[17] = fs->dispatch_8 ? fs->base.dispatch_grf_start_reg : 0;
    header[18] = fs->dispatch_16 ? fs->dispatch_grf_start_reg_16 : 0;
    header[19] = vs->base.urb_read_length;
    header[20] = map->num_slots;
    header[21] = varying_count ? first : 0;
    header[22] = varying_count;
    header[23] = fs->barycentric_interp_modes;
    header[24] = fs_layout->textures;
    header[25] = (fs->uses_kill ? INTEL_PROGRAM_KILL : 0) |
        (fs->uses_vmask ? INTEL_PROGRAM_VMASK : 0) |
        (fs->uses_src_depth ? INTEL_PROGRAM_SOURCE_DEPTH : 0) |
        (fs->uses_src_w ? INTEL_PROGRAM_SOURCE_W : 0);
    header[26] = flat & 255;
    header[27] = flat >> 8;

    unsigned assigned = 0;
    for (unsigned i = 0; i < fs->urb_setup_attribs_count; ++i) {
        unsigned varying = fs->urb_setup_attribs[i];
        if (varying >= ARRAY_SIZE(fs->urb_setup))
            return false;

        int attribute = fs->urb_setup[varying];
        int relative_slot = map->varying_to_slot[varying] - 2 * (int)first;
        if (attribute < 0 || (unsigned)attribute >= varying_count ||
            relative_slot < 0 || relative_slot > 31)
            return false;

        header[28 + attribute] = relative_slot;
        assigned |= 1U << attribute;
    }

    return assigned == ((1U << varying_count) - 1);
}

static bool write_reflection(FILE *file, const struct reflection *reflection)
{
    unsigned offset = 0;
    for (unsigned i = 0; i < reflection->count; ++i) {
        const struct reflected_symbol *symbol = &reflection->symbols[i];
        const uint32_t values[] = {symbol->kind, offset, symbol->type, symbol->array_size,
            symbol->location, symbol->placement[0], symbol->placement[1]};
        uint8_t record[INTEL_PROGRAM_SYMBOL_BYTES];
        for (unsigned j = 0; j < ARRAY_SIZE(values); ++j)
            intelProgramWrite32(record + 4 * j, values[j]);
        if (fwrite(record, sizeof(record), 1, file) != 1)
            return false;
        offset += strlen(symbol->name) + 1 + (symbol->append_array_suffix ? 3 : 0);
    }

    for (unsigned i = 0; i < reflection->count; ++i) {
        const struct reflected_symbol *symbol = &reflection->symbols[i];
        size_t length = strlen(symbol->name);
        if (fwrite(symbol->name, length, 1, file) != 1)
            return false;
        if (symbol->append_array_suffix) {
            if (fwrite("[0]", 4, 1, file) != 1)
                return false;
        } else if (fputc(0, file) == EOF) {
            return false;
        }
    }

    return true;
}

static bool write_program(const char *name, const unsigned *vs_code, const unsigned *fs_code,
                          const struct brw_vs_prog_data *vs, const struct brw_fs_prog_data *fs,
                          const struct binding_layout *vs_layout, const struct binding_layout *fs_layout,
                          const struct reflection *reflection)
{
    uint8_t header[INTEL_PROGRAM_REFLECTION_HEADER] = {0};
    if (!encode_program_header(header, vs, fs, vs_layout, fs_layout))
        return false;

    unsigned header_bytes = INTEL_PROGRAM_HEADER;
    if (reflection) {
        header_bytes = INTEL_PROGRAM_REFLECTION_HEADER;
        header[3] = 3;
        intelProgramWrite32(header + 48, reflection->count);
        intelProgramWrite32(header + 52, reflection->name_bytes);
        intelProgramWrite32(header + 56, reflection->attribute_mask);
    }

    FILE *file = fopen(name, "wb");
    if (!file)
        return false;

    unsigned ps_bytes = intelProgramRead32(header + 8) + intelProgramRead32(header + 12);
    bool ok = fwrite(header, header_bytes, 1, file) == 1 &&
        write_instructions(file, vs_code, intelProgramRead32(header + 4)) &&
        write_instructions(file, fs_code, ps_bytes) &&
        (!reflection || write_reflection(file, reflection));
    ok = fclose(file) == 0 && ok;
    if (!ok)
        remove(name);
    return ok;
}

static bool apply_bindings(struct gl_shader_program *program, const char *path)
{
    FILE *file = fopen(path, "r");
    if (!file)
        return false;

    bool valid = true;
    char line[2048], name[1024], extra[2];
    while (fgets(line, sizeof(line), file)) {
        unsigned location;
        int fields = sscanf(line, "%u %1023s %1s", &location, name, extra);
        if (fields == EOF)
            continue;
        if (fields != 2 || location >= INTEL_PROGRAM_MAX_ATTRIBUTES || !strncmp(name, "gl_", 3)) {
            valid = false;
            break;
        }
        string_to_uint_map_put(program->AttributeBindings, VERT_ATTRIB_GENERIC0 + location, name);
    }

    valid = valid && !ferror(file);
    return fclose(file) == 0 && valid;
}

struct compile_input {
    char **shaders;
    unsigned version;
    const char *bindings;
    const char *vertex_output;
    const char *fragment_output;
    const char *bundle;
    bool trace_nir;
};

static int compile_pair(struct brw_compiler *compiler, const struct compile_input *input)
{
    const unsigned align = __alignof__(struct gl_context);
    void *buffer = calloc(1, sizeof(struct gl_context) + align - 1);
    if (!buffer)
        return 3;

    struct gl_context *ctx = (void *)(((uintptr_t)buffer + align - 1) & ~(uintptr_t)(align - 1));
    struct nir_shader_compiler_options options[] = {
        { .max_unroll_iterations = compiler->nir_options[MESA_SHADER_VERTEX].max_unroll_iterations },
        { .max_unroll_iterations = compiler->nir_options[MESA_SHADER_FRAGMENT].max_unroll_iterations },
    };
    trace("Parsing GLSL");
    struct gl_shader_program *program = compileIntelShaders(ctx, input->version, 2, input->shaders, options);
    int status = 4;
    if (!program)
        goto done;
    if (input->bindings && !apply_bindings(program, input->bindings)) {
        fprintf(stdout, "Invalid attribute bindings\n");
        goto done;
    }

    trace("Linking GLSL");
    link_shaders_init(ctx, program);
    if (!gl_nir_link_glsl(ctx, program) || !program->data->LinkStatus) {
        fprintf(stdout, "%s\n", program->data->InfoLog ? program->data->InfoLog : "link failed");
        goto done;
    }

    struct gl_program *vertex = program->_LinkedShaders[MESA_SHADER_VERTEX]->Program;
    struct gl_program *fragment = program->_LinkedShaders[MESA_SHADER_FRAGMENT]->Program;
    nir_shader *vs = vertex->nir;
    nir_shader *fs = fragment->nir;
    if (!vs || !fs)
        goto done;

    if (input->bindings)
        nir_build_program_resource_list(&ctx->Const, program, false);

    // The BRW backend assigns packed VS inputs and FS interpolation slots.
    // Restore variable IO after GLSL link-time lowering, as the state tracker does.
    nir_unlower_io_to_vars(vs, false);
    nir_unlower_io_to_vars(fs, false);
    struct binding_layout vs_layout = {0}, fs_layout = {0};
    if (!lower_uniforms(vs, vertex, program) || !lower_uniforms(fs, fragment, program) ||
        !assign_bindings(vs, &vs_layout) || !assign_bindings(fs, &fs_layout)) {
        fprintf(stdout, "Unsupported resource binding in the compiler probe\n");
        goto done;
    }
    if ((vs_layout.buffers && !vs->info.first_ubo_is_default_ubo) ||
        (fs_layout.buffers && !fs->info.first_ubo_is_default_ubo)) {
        fprintf(stdout, "Explicit uniform blocks are outside this compiler interface\n");
        goto done;
    }
    vs_layout.uniform_words = vs_layout.buffers ? vertex->Parameters->NumParameterValues : 0;
    fs_layout.uniform_words = fs_layout.buffers ? fragment->Parameters->NumParameterValues : 0;
    nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
    nir_shader_gather_info(fs, nir_shader_get_entrypoint(fs));
    trace("Running Intel NIR passes");
    const struct brw_nir_compiler_opts preprocess = {0};
    brw_preprocess_nir(compiler, vs, &preprocess);
    brw_preprocess_nir(compiler, fs, &preprocess);
    if (input->trace_nir || getenv("INTEL_PROBE_TRACE")) {
        FILE *trace_output = input->trace_nir ? stdout : stderr;
        fprintf(trace_output, "VS outputs=%llx, FS inputs=%llx\n",
            (unsigned long long)vs->info.outputs_written, (unsigned long long)fs->info.inputs_read);
        nir_print_shader(vs, trace_output);
        nir_print_shader(fs, trace_output);
    }

    struct brw_vs_prog_key vs_key = {
        .base.vue_layout = INTEL_VUE_LAYOUT_FIXED, .max_payload_percent = 90,
    };
    struct brw_vs_prog_data vs_data = {0};
    struct brw_compile_vs_params vs_params = {{
        .mem_ctx = compiler, .nir = vs, .key = &vs_key.base, .prog_data = &vs_data.base.base,
    }};
    trace("Compiling VS");
    const unsigned *vscode = brw_compile_vs(compiler, &vs_params);
    if (!vscode) {
        fprintf(stdout, "VS: %s\n", vs_params.base.error_str);
        goto done;
    }

    struct brw_fs_prog_key fs_key = {
        .base.vue_layout = INTEL_VUE_LAYOUT_FIXED, .nr_color_regions = 1,
        .ignore_sample_mask_out = true,
    };
    struct brw_fs_prog_data fs_data = {0};
    struct brw_compile_fs_params fs_params = {
        .base = {.mem_ctx = compiler, .nir = fs, .key = &fs_key.base, .prog_data = &fs_data.base},
        .vue_map = &vs_data.base.vue_map, .max_polygons = 1,
    };
    trace("Compiling FS");
    const unsigned *fscode = brw_compile_fs(compiler, &fs_params);
    if (!fscode) {
        fprintf(stdout, "FS: %s\n", fs_params.base.error_str);
        goto done;
    }

    if (vs_data.base.base.const_data_size || fs_data.base.const_data_size) {
        fprintf(stdout, "The probe only serializes instruction streams.\n");
        goto done;
    }
    if (verbose) {
        describe_pipeline(&vs_data, &fs_data);
        printf("BTI counts VS rt=%u tex=%u ubo=%u; FS rt=%u tex=%u ubo=%u\n",
               vs_layout.render_targets, vs_layout.textures, vs_layout.buffers,
               fs_layout.render_targets, fs_layout.textures, fs_layout.buffers);
    }
    struct reflection reflection = {0};
    if (input->bindings) {
        reflection.symbols = ralloc_array(program, struct reflected_symbol, INTEL_PROGRAM_MAX_SYMBOLS);
        const struct binding_layout *layouts[] = {&vs_layout, &fs_layout};
        if (!reflection.symbols || !reflect_attributes(&reflection, program, &vs_data) ||
            !reflect_uniforms(&reflection, program, layouts)) {
            fprintf(stdout, "Unsupported shader reflection\n");
            goto done;
        }
    }
    if ((!input->vertex_output || write_code(input->vertex_output, vscode, vs_data.base.base.program_size)) &&
        (!input->fragment_output || write_code(input->fragment_output, fscode, fs_data.base.program_size))) {
        if (verbose)
            printf("VS %u bytes, FS %u bytes\n", vs_data.base.base.program_size, fs_data.base.program_size);
        if (!input->bundle || write_program(input->bundle, vscode, fscode, &vs_data, &fs_data,
                                            &vs_layout, &fs_layout, input->bindings ? &reflection : NULL))
            status = 0;
        else
            fprintf(stdout, "Shader state is outside the driver's current runtime program format\n");
    }

done:
    if (program)
        standalone_compiler_cleanup(program, ctx);
    free(buffer);
    return status;
}

static void compiler_message(void *data, unsigned *id, const char *format, ...)
{
    (void)data;
    (void)id;
    va_list args;
    va_start(args, format);
    vfprintf(stdout, format, args);
    va_end(args);
}

static void compiler_performance(void *data, unsigned *id, const char *format, ...)
{
    (void)data;
    (void)id;
    if (verbose) {
        va_list args;
        va_start(args, format);
        vfprintf(stdout, format, args);
        va_end(args);
    }
}

static int disassemble_program(const struct intel_device_info *device, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 2;
    uint8_t bytes[INTEL_PROGRAM_REFLECTION_HEADER + INTEL_PROGRAM_HEAP];
    size_t read = fread(bytes, 1, sizeof(bytes), file);
    bool ok = !ferror(file);
    fclose(file);
    if (!ok || read < INTEL_PROGRAM_HEADER || memcmp(bytes, "IGP", 3))
        return 2;

    size_t offset = bytes[3] == 3 ? INTEL_PROGRAM_REFLECTION_HEADER : INTEL_PROGRAM_HEADER;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned size = intelProgramRead32(bytes + 4 + 4 * i);
        if (offset > read || size > read - offset)
            return 2;
        if (size) {
            printf("Stage %u at %zu\n", i, offset);
            struct gen_print_params print = {.devinfo = device, .fp = stdout,
                .flags = GEN_PRINT_BYTE_OFFSETS, .raw_bytes = bytes + offset,
                .raw_bytes_size = size, .program_subset = true};
            if (!gen_print(&print))
                return 2;
        }
        offset += size;
    }

    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && (!strcmp(argv[1], "CHECK100") || !strcmp(argv[1], "CHECK300"))) {
        const size_t align = __alignof__(struct gl_context);
        void *storage = calloc(1, sizeof(struct gl_context) + align - 1);
        if (!storage)
            return 3;

        struct gl_context *ctx = (void *)(((uintptr_t)storage + align - 1) & ~(uintptr_t)(align - 1));
        const struct nir_shader_compiler_options options[2] = {0};
        unsigned version = argv[1][5] == '1' ? 100 : 300;
        struct gl_shader_program *program = compileIntelShaders(ctx, version, 1, argv + 2, options);
        bool ok = program != NULL;
        if (program)
            standalone_compiler_cleanup(program, ctx);
        free(storage);
        return ok ? 0 : 5;
    }
    if (argc == 4 && !strcmp(argv[1], "DUMP")) {
        struct intel_device_info device = {0};
        return intel_device_info_from_json(argv[2], &device) ? disassemble_program(&device, argv[3]) : 2;
    }
    if (argc != 6 && argc != 7)
        return 2;
    struct compile_input input = {.shaders = argv + 2, .version = 300,
        .vertex_output = argv[4], .fragment_output = argv[5], .bundle = argc == 7 ? argv[6] : NULL};
    const char *device_path = argv[1];
    bool trace_nir = argc == 7 && !strncmp(argv[1], "TRACE", 5);
    if (argc == 7 && (trace_nir || !strncmp(argv[1], "ES", 2))) {
        const char *version = argv[1] + (trace_nir ? 5 : 2);
        if (strcmp(version, "100") && strcmp(version, "300"))
            return 2;
        input = (struct compile_input){.shaders = argv + 3, .version = version[0] == '1' ? 100 : 300,
            .bindings = argv[5], .bundle = argv[6], .trace_nir = trace_nir};
        device_path = argv[2];
    }
    /* Mesa restores serialized fields and sets platform workarounds by
     * ORing into a caller-owned bitset. Start with an empty bitset. */
    struct intel_device_info device = {0};
    if (!intel_device_info_from_json(device_path, &device) || device.ver != 9)
        return 2;
    process_intel_debug_variable();
    struct brw_compiler *compiler = brw_compiler_create(NULL, &device);
    if (!compiler)
        return 3;
    verbose = trace_nir || !input.bindings;
    compiler->shader_debug_log = compiler_message;
    compiler->shader_perf_log = compiler_performance;
    int status = compile_pair(compiler, &input);
    ralloc_free(compiler);
    return status;
}
