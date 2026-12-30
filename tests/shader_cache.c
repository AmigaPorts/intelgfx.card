/* SPDX-License-Identifier: MPL-2.0 */
#include "rtg3d_trial.h"
#include "rtg_program.h"

#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

static const char vertex[] = "attribute vec2 pos; void main(){gl_Position=vec4(pos,0.,1.);}";
static const char fragment[] = "precision mediump float; void main(){gl_FragColor=vec4(0.,1.,0.,1.);}";

static LONG tick(const struct DateStamp* date)
{
    return date->ds_Minute * 60 * TICKS_PER_SECOND + date->ds_Tick;
}

static BOOL compile(struct RTGShaderContext* ctx, const struct RTG3DProgramInfo* program,
    const char* label, UBYTE** binary, ULONG* size)
{
    struct DateStamp start, finish;
    DateStamp(&start);
    LONG status = intelRTGCompile(ctx, program, binary, size);
    DateStamp(&finish);
    printf("%s: rc=%ld, bytes=%lu, ticks=%ld, cache=%lu\n", label, (long)status,
        (unsigned long)*size, (long)(tick(&finish) - tick(&start)), (unsigned long)ctx->shader_cache->bytes);
    return status == RTG3D_OK;
}

int main(void)
{
    struct IntelShaderCache cache = {0};
    InitSemaphore(&cache.lock);
    struct RTGShaderContext ctx = {.exec = SysBase, .shader_cache = &cache};

    struct RTG3DShaderSource sources[] = {
        {.stage = RTG3D_VERTEX_SHADER, .source = vertex, .length = sizeof(vertex) - 1},
        {.stage = RTG3D_FRAGMENT_SHADER, .source = fragment, .length = sizeof(fragment) - 1}
    };
    struct RTG3DAttribBinding binding = {.location = 3, .name = "pos"};
    struct RTG3DProgramInfo program = {
        .size = sizeof(program), .sourceCount = 2, .sources = sources, .glslVersion = 100,
        .attribBindingCount = 1, .attribBindings = &binding
    };

    int result = RETURN_ERROR;
    UBYTE* cold = NULL;
    UBYTE* warm = NULL;
    UBYTE* variant = NULL;
    ULONG size = 0, warm_size = 0, variant_size = 0;
    if (!compile(&ctx, &program, "cold shader", &cold, &size) || !cache.bytes) {
        goto done;
    }
    struct IntelCompilerImage* image = ctx.compiler;
    if (intelRTGValidate(&ctx, &sources[0], 100, NULL, 0) != RTG3D_OK ||
        (image && ctx.compiler != image)) {
        goto done;
    }

    ULONG used = cache.bytes;
    char log[256];
    if (intelRTGValidate(&ctx, &sources[0], 100, log, sizeof(log)) != RTG3D_OK ||
        log[0] || cache.bytes <= used) {
        goto done;
    }

    // A hit in a fresh context needs no staged compiler and clears the caller's log.
    intelRTGReleaseCompiler(&ctx);
    used = cache.bytes;
    log[0] = '!';
    if (intelRTGValidate(&ctx, &sources[0], 100, log, sizeof(log)) != RTG3D_OK ||
        log[0] || ctx.compiler || cache.bytes != used) {
        goto done;
    }

    struct RTG3DShaderSource invalid = sources[0];
    invalid.stage = RTG3D_FRAGMENT_SHADER;
    if (intelRTGValidate(&ctx, &invalid, 100, log, sizeof(log)) != RTG3D_INVALID ||
        !log[0] || cache.bytes != used) {
        goto done;
    }
    char broken[sizeof(vertex)];
    memcpy(broken, vertex, sizeof(vertex));
    broken[0] = '@';
    invalid = sources[0];
    invalid.source = broken;
    if (intelRTGValidate(&ctx, &invalid, 100, log, sizeof(log)) != RTG3D_INVALID ||
        !log[0] || cache.bytes != used) {
        goto done;
    }
    puts("stage validation hit, wrong stage and changed source passed");

    UBYTE first = cold[0];
    cold[0] ^= 0xff;
    struct RTG3DShaderSource swap = sources[0];
    sources[0] = sources[1];
    sources[1] = swap;
    // Keep an extra lock open so the file system cannot reuse the previous lock.
    BPTR held = Lock("LIBS:intelgfx/intelglslc", ACCESS_READ);
    if (!held) {
        goto done;
    }
    BOOL hit = compile(&ctx, &program, "same sources in reverse order", &warm, &warm_size);
    UnLock(held);
    if (!hit || cache.bytes != used || warm_size != size || warm[0] != first ||
        memcmp(cold + 1, warm + 1, size - 1)) {
        goto done;
    }
    binding.location = 4;
    if (!compile(&ctx, &program, "different attribute location", &variant, &variant_size) ||
        cache.bytes <= used || (variant_size == warm_size && !memcmp(variant, warm, warm_size))) {
        goto done;
    }
    FreeVec(variant);
    variant = NULL;
    used = cache.bytes;
    struct DateStamp date;
    DateStamp(&date);
    --date.ds_Days;
    if (!SetFileDate("LIBS:intelgfx/kbl.json", &date) ||
        !compile(&ctx, &program, "compiler configuration touched", &variant, &variant_size) || cache.bytes <= used) {
        goto done;
    }
    result = RETURN_OK;

done:
    FreeVec(variant);
    FreeVec(warm);
    FreeVec(cold);
    intelRTGReleaseCompiler(&ctx);
    clearIntelShaderCache(SysBase, &cache);
    printf("cache release: %lu bytes retained\n", (unsigned long)cache.bytes);
    return ctx.compiler || cache.first || cache.bytes ? RETURN_ERROR : result;
}
