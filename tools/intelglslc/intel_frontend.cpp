/* SPDX-License-Identifier: MIT */
#include "compiler/glsl/standalone.h"
#include "compiler/glsl/standalone_scaffolding.h"
#include "compiler/glsl/glsl_parser_extras.h"
#include "main/mtypes.h"
#include "pipe/p_screen.h"
#include "nir_shader_compiler_options.h"
#include "util/ralloc.h"
#include <cstdio>
#include <cstring>

static char *readSource(struct gl_shader_program *owner, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return nullptr;

    char *source = nullptr;
    if (fseek(file, 0, SEEK_END) == 0) {
        long size = ftell(file);
        if (size >= 0 && fseek(file, 0, SEEK_SET) == 0) {
            source = ralloc_array(owner, char, (size_t)size + 1);
            if (source && fread(source, 1, (size_t)size, file) == (size_t)size)
                source[size] = 0;
            else
                source = nullptr;
        }
    }
    fclose(file);
    return source;
}

/* Mesa's standalone tool sets graphics limits for ES 1.00 and ES 3.00.
 * Set the actual 68k frontend's advertised limits before compiling or
 * linking, also when the context accepts GLSL ES 3.10. */
extern "C" struct gl_shader_program *compileIntelShaders(struct gl_context *ctx, unsigned version,
    unsigned count, char **paths, const struct nir_shader_compiler_options *stage_options)
{
    struct standalone_options opts = {};
    opts.glsl_version = version;
    struct gl_shader_program *program = standalone_compile_shader(&opts, 0, nullptr, ctx);
    if (!program)
        return nullptr;

    /* Kaby Lake reads fragment position from the pixel shader hardware payload. */
    ctx->Const.GLSLFragCoordIsSysVal = true;
    ctx->screen->nir_options[MESA_SHADER_VERTEX] = &stage_options[0];
    ctx->screen->nir_options[MESA_SHADER_FRAGMENT] = &stage_options[1];
    ctx->Version = version == 100 ? 20 : version / 10;
    ctx->Const.GLSLVersion = version;
    ctx->Const.MaxCombinedTextureImageUnits = version >= 310 ? 48 : 32;
    ctx->Const.MaxVarying = 16;
    auto &vs = ctx->Const.Program[MESA_SHADER_VERTEX];
    auto &fs = ctx->Const.Program[MESA_SHADER_FRAGMENT];
    vs.MaxAttribs = 16;
    vs.MaxTextureImageUnits = fs.MaxTextureImageUnits = 16;
    vs.MaxOutputComponents = fs.MaxInputComponents = 64;
    vs.MaxUniformComponents = 4088 * 4;
    fs.MaxUniformComponents = 4095 * 4;
    vs.MaxCombinedUniformComponents = version >= 300 ? 262112 : vs.MaxUniformComponents;
    fs.MaxCombinedUniformComponents = version >= 300 ? 262140 : fs.MaxUniformComponents;

    for (unsigned i = 0; i < count; ++i) {
        const char *ext = strrchr(paths[i], '.');
        GLenum type;
        if (ext && !strcmp(ext, ".vert"))
            type = GL_VERTEX_SHADER;
        else if (ext && !strcmp(ext, ".frag"))
            type = GL_FRAGMENT_SHADER;
        else if (ext && !strcmp(ext, ".comp") && version >= 310)
            type = GL_COMPUTE_SHADER;
        else {
            printf("Unsupported file or shader stage: %s\n", paths[i]);
            goto fail;
        }

        char *source = readSource(program, paths[i]);
        if (!source) {
            printf("Could not read shader source: %s\n", paths[i]);
            goto fail;
        }
        struct gl_shader *shader = standalone_add_shader_source(ctx, program, type, source);
        _mesa_glsl_compile_shader(ctx, shader, nullptr, false, false, true);
        if (shader->InfoLog && *shader->InfoLog)
            fputs(shader->InfoLog, stdout);
        if (!shader->CompileStatus)
            goto fail;
    }
    return program;

fail:
    standalone_compiler_cleanup(program, ctx);
    return nullptr;
}
