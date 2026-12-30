/* SPDX-License-Identifier: MPL-2.0 */
#include "rtg_program.h"
#include "rtg3d_trial.h"
#include <dos/dostags.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/dos.h>
#include <proto/exec.h>
#include <stddef.h>

enum {
    SHADER_CACHE_BYTES = 8 * 1024 * 1024,
    SHADER_CACHE_KEY_LIMIT = 256 * 1024,
    COMPILER_STACK = 4UL << 20,
    COPY_BLOCK = 128 * 1024
};

static const char compiler_path[] = "LIBS:intelgfx/intelglslc";
static const char compiler_config[] = "LIBS:intelgfx/kbl.json";

struct CompilerFile {
    BPTR volume;
    LONG key, length, days, minute, tick, protection;
};

struct IntelCompilerImage {
    struct CompilerFile source;
    struct DosLibrary* dos;
    BPTR lock;
    char directory[24];
    char path[40];
};

struct IntelShaderCacheEntry {
    struct IntelShaderCacheEntry* next;
    struct CompilerFile files[2];
    ULONG bytes, key_size, binary_size;
    UBYTE data[];
};

static BOOL sameBytes(const void* a, const void* b, ULONG length)
{
    const UBYTE* left = a;
    const UBYTE* right = b;
    for (ULONG i = 0; i < length; ++i) {
        if (left[i] != right[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

static BOOL identifyFile(struct DosLibrary* DOSBase, const char* path, struct CompilerFile* stamp)
{
    BPTR lock = Lock((STRPTR)path, ACCESS_READ);
    if (!lock) {
        return FALSE;
    }

    struct FileInfoBlock info __attribute__((aligned(4)));
    BOOL found = Examine(lock, &info) && info.fib_DirEntryType < 0;
    if (found) {
        // fib_DiskKey can vary between shared locks of the same file.
        // Use the file key on its volume, alongside the size and datestamp.
        const struct FileLock* file = (const struct FileLock*)BADDR(lock);
        stamp->volume = file->fl_Volume;
        stamp->key = file->fl_Key;
        stamp->length = info.fib_Size;
        stamp->days = info.fib_Date.ds_Days;
        stamp->minute = info.fib_Date.ds_Minute;
        stamp->tick = info.fib_Date.ds_Tick;
        stamp->protection = info.fib_Protection & (FIBF_EXECUTE | FIBF_SCRIPT);
    }
    UnLock(lock);
    return found;
}

static ULONG bindingBytes(const char* name, ULONG remaining)
{
    if (name) {
        for (ULONG i = 0; i < remaining; ++i) {
            if (!name[i]) {
                return i + 1;
            }
        }
    }
    return 0;
}

static UBYTE* makeKey(struct ExecBase* SysBase, const struct RTG3DProgramInfo* info,
    const struct RTG3DShaderSource* const stages[2], ULONG count, ULONG* size)
{
    const ULONG header[] = {info->glslVersion, stages[0]->length, stages[1]->length, count};
    ULONG length = sizeof(header);
    for (unsigned stage = 0; stage < 2; ++stage) {
        if (stages[stage]->length > SHADER_CACHE_KEY_LIMIT - length) {
            return NULL;
        }
        length += stages[stage]->length;
    }
    for (ULONG i = 0; i < count; ++i) {
        if (SHADER_CACHE_KEY_LIMIT - length <= sizeof(ULONG) * 2) {
            return NULL;
        }
        length += sizeof(ULONG) * 2;
        ULONG name = bindingBytes(info->attribBindings[i].name, SHADER_CACHE_KEY_LIMIT - length);
        if (!name) {
            return NULL;
        }
        length += name;
    }

    UBYTE* key = AllocVec(length, MEMF_ANY);
    if (!key) {
        return NULL;
    }
    CopyMem((APTR)header, key, sizeof(header));
    UBYTE* next = key + sizeof(header);
    for (unsigned stage = 0; stage < 2; ++stage) {
        CopyMem((APTR)stages[stage]->source, next, stages[stage]->length);
        next += stages[stage]->length;
    }
    for (ULONG i = 0; i < count; ++i) {
        const struct RTG3DAttribBinding* binding = &info->attribBindings[i];
        ULONG name = bindingBytes(binding->name, key + length - next - sizeof(ULONG) * 2);
        const ULONG fields[] = {binding->location, name};
        CopyMem((APTR)fields, next, sizeof(fields));
        next += sizeof(fields);
        CopyMem((APTR)binding->name, next, name);
        next += name;
    }
    *size = length;
    return key;
}

static BOOL getShader(struct ExecBase* SysBase, struct IntelShaderCache* cache, const struct CompilerFile files[2],
    const UBYTE* key, ULONG key_size, UBYTE** output, ULONG* size)
{
    BOOL found = FALSE;
    ObtainSemaphore(&cache->lock);
    for (struct IntelShaderCacheEntry** link = &cache->first; *link; link = &(*link)->next) {
        struct IntelShaderCacheEntry* entry = *link;
        if (entry->key_size != key_size || !sameBytes(entry->files, files, sizeof(entry->files)) ||
            !sameBytes(entry->data, key, key_size)) {
            continue;
        }

        if (output) {
            UBYTE* binary = AllocVec(entry->binary_size, MEMF_ANY);
            if (!binary) {
                break;
            }
            CopyMem(entry->data + key_size, binary, entry->binary_size);
            *output = binary;
            *size = entry->binary_size;
        }
        *link = entry->next;
        entry->next = cache->first;
        cache->first = entry;
        found = TRUE;
        break;
    }
    ReleaseSemaphore(&cache->lock);
    return found;
}

static void putShader(struct ExecBase* SysBase, struct IntelShaderCache* cache, const struct CompilerFile files[2],
    const UBYTE* key, ULONG key_size, const UBYTE* binary, ULONG binary_size)
{
    const ULONG overhead = sizeof(struct IntelShaderCacheEntry) + key_size;
    if (binary_size > SHADER_CACHE_BYTES - overhead) {
        return;
    }
    ULONG bytes = overhead + binary_size;
    struct IntelShaderCacheEntry* entry = AllocVec(bytes, MEMF_ANY);
    if (!entry) {
        return;
    }
    CopyMem((APTR)files, entry->files, sizeof(entry->files));
    entry->bytes = bytes;
    entry->key_size = key_size;
    entry->binary_size = binary_size;
    CopyMem((APTR)key, entry->data, key_size);
    if (binary_size) {
        CopyMem((APTR)binary, entry->data + key_size, binary_size);
    }

    ObtainSemaphore(&cache->lock);
    while (cache->bytes > SHADER_CACHE_BYTES - bytes) {
        struct IntelShaderCacheEntry** tail = &cache->first;
        while ((*tail)->next) {
            tail = &(*tail)->next;
        }
        cache->bytes -= (*tail)->bytes;
        FreeVec(*tail);
        *tail = NULL;
    }
    entry->next = cache->first;
    cache->first = entry;
    cache->bytes += bytes;
    ReleaseSemaphore(&cache->lock);
}

void clearIntelShaderCache(struct ExecBase* SysBase, struct IntelShaderCache* cache)
{
    ObtainSemaphore(&cache->lock);
    while (cache->first) {
        struct IntelShaderCacheEntry* entry = cache->first;
        cache->first = entry->next;
        FreeVec(entry);
    }
    cache->bytes = 0;
    ReleaseSemaphore(&cache->lock);
}

static char *text(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    *p = 0;
    return p;
}
static char *hex(char *p, ULONG x)
{
    for (unsigned i = 0; i < 8; ++i) {
        *p++ = "0123456789abcdef"[x >> 28];
        x <<= 4;
    }
    *p = 0;
    return p;
}
static BOOL source(struct DosLibrary *DOSBase, const char *path, const struct RTG3DShaderSource *shader)
{
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return FALSE;
    BOOL ok = Write(f, (APTR)shader->source, shader->length) == (LONG)shader->length;
    return Close(f) && ok;
}
static BOOL bindings(struct DosLibrary *DOSBase, const char *path, const struct RTG3DProgramInfo *info, ULONG count)
{
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return FALSE;
    BOOL ok = TRUE;
    for (ULONG i = 0; ok && i < count; ++i) {
        const struct RTG3DAttribBinding *b = &info->attribBindings[i];
        if (!b->name || !*b->name || b->location >= 16) { ok = FALSE; break; }
        ULONG n = 0;
        while (b->name[n]) {
            UBYTE c = b->name[n];
            if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) break;
            ++n;
        }
        /* An identifier with a non-GLSL character cannot be a shader input. */
        if (b->name[n]) continue;
        char num[3] = { '1', '0' + b->location % 10, ' ' };
        unsigned start = b->location < 10;
        ok = Write(f,num + start,3-start) == (LONG)(3-start) && Write(f,(APTR)b->name,n) == (LONG)n && Write(f,"\n",1) == 1;
    }
    return Close(f) && ok;
}
static BOOL makeWorkDir(struct ExecBase* SysBase, struct DosLibrary* DOSBase, char dir[28])
{
    char* suffix = text(hex(text(dir, "T:IntelGL-"), (ULONG)FindTask(NULL)), "-");
    ULONG seq = 0;
    BPTR lock;
    do {
        hex(suffix, seq++);
        lock = CreateDir((STRPTR)dir);
    } while (!lock && IoErr() == ERROR_OBJECT_EXISTS && seq);
    if (!lock) return FALSE;
    UnLock(lock);
    return TRUE;
}

static BOOL sameImage(struct DosLibrary* DOSBase, const struct IntelCompilerImage* image)
{
    BPTR lock = Lock((STRPTR)image->path, ACCESS_READ);
    if (!lock) {
        return FALSE;
    }

    BOOL same = SameLock(lock, image->lock) == LOCK_SAME;
    UnLock(lock);
    return same;
}

void intelRTGReleaseCompiler(struct RTGShaderContext* ctx)
{
    struct IntelCompilerImage* image = ctx->compiler;
    if (!image) {
        return;
    }

    struct ExecBase* SysBase = ctx->exec;
    struct DosLibrary* DOSBase = image->dos;
    BOOL owned = sameImage(DOSBase, image);
    ctx->compiler = NULL;
    UnLock(image->lock);
    if (owned) {
        DeleteFile((STRPTR)image->path);
        DeleteFile((STRPTR)image->directory);
    }
    CloseLibrary((APTR)DOSBase);
    FreeVec(image);
}

static BOOL copyCompiler(struct ExecBase* SysBase, struct DosLibrary* DOSBase,
    const char* path, LONG length)
{
    UBYTE* buffer = AllocVec(COPY_BLOCK, MEMF_PUBLIC);
    if (!buffer) {
        return FALSE;
    }

    BPTR input = Open((STRPTR)compiler_path, MODE_OLDFILE);
    BPTR output = input ? Open((STRPTR)path, MODE_NEWFILE) : 0;
    BOOL ok = FALSE;
    if (output) {
        while (length > 0) {
            LONG bytes = Read(input, buffer, length < COPY_BLOCK ? length : COPY_BLOCK);
            if (bytes <= 0 || Write(output, buffer, bytes) != bytes) {
                break;
            }
            length -= bytes;
        }
        ok = Close(output) && !length;
    }
    if (input) {
        Close(input);
    }
    FreeVec(buffer);
    return ok;
}

// Each CLI invocation needs fresh writable segments. Keep the executable
// file in RAM for this context, never a previously executed segment list.
static const char* compilerPath(struct RTGShaderContext* ctx, struct DosLibrary* DOSBase,
    const struct CompilerFile* tool)
{
    struct ExecBase* SysBase = ctx->exec;
    struct IntelCompilerImage* image = ctx->compiler;
    if (image && sameBytes(tool, &image->source, sizeof(*tool)) && sameImage(DOSBase, image)) {
        return image->path;
    }
    intelRTGReleaseCompiler(ctx);

    // Leave room for both the file and LoadSeg's copy plus the compiler stack.
    ULONG available = AvailMem(MEMF_PUBLIC);
    if (tool->length <= 0 || tool->protection ||
        available <= COMPILER_STACK || (ULONG)tool->length > (available - COMPILER_STACK) / 2) {
        return compiler_path;
    }

    BPTR ram = Lock("RAM:", ACCESS_READ);
    if (!ram) {
        return compiler_path;
    }
    BOOL inRam = ((const struct FileLock*)BADDR(ram))->fl_Volume == tool->volume;
    UnLock(ram);
    if (inRam) {
        return compiler_path;
    }

    image = AllocVec(sizeof(*image), MEMF_PUBLIC | MEMF_CLEAR);
    if (!image) {
        return compiler_path;
    }
    hex(text(image->directory, "RAM:IntelGL-"), (ULONG)ctx);
    text(text(image->path, image->directory), "/intelglslc");
    BPTR directory = CreateDir((STRPTR)image->directory);
    if (!directory) {
        FreeVec(image);
        return compiler_path;
    }
    UnLock(directory);

    struct CompilerFile after;
    if (!copyCompiler(SysBase, DOSBase, image->path, tool->length) ||
        !identifyFile(DOSBase, compiler_path, &after) || !sameBytes(tool, &after, sizeof(after))) {
        goto failed;
    }

    image->lock = Lock((STRPTR)image->path, ACCESS_READ);
    if (!image->lock) {
        goto failed;
    }
    image->dos = (APTR)OpenLibrary("dos.library", 37);
    if (!image->dos) {
        UnLock(image->lock);
        goto failed;
    }
    image->source = *tool;
    ctx->compiler = image;
    return image->path;

failed:
    DeleteFile((STRPTR)image->path);
    DeleteFile((STRPTR)image->directory);
    FreeVec(image);
    return compiler_path;
}

static LONG runCompiler(struct DosLibrary* DOSBase, const char* command, const char* logPath)
{
    BPTR in = Open("NIL:", MODE_OLDFILE);
    BPTR out = Open((STRPTR)(logPath ? logPath : "NIL:"), MODE_NEWFILE);
    struct TagItem tags[] = {{SYS_Input, in}, {SYS_Output, out}, {NP_StackSize, COMPILER_STACK},
        {NP_WindowPtr, (ULONG)-1}, {TAG_DONE, 0}};
    LONG rc = in && out ? SystemTagList((STRPTR)command, tags) : -1;
    LONG error = IoErr();
    if (out) Close(out);
    if (in) Close(in);
    SetIoErr(error);
    return rc;
}

static LONG compilerUnavailable(struct DosLibrary* DOSBase)
{
    return IoErr() == ERROR_NO_FREE_STORE ? RTG3D_NO_MEMORY : RTG3D_UNSUPPORTED;
}

LONG intelRTGValidate(struct RTGShaderContext* ctx, const struct RTG3DShaderSource* shader,
    ULONG version, char* log, ULONG logSize)
{
    if (logSize && !log) return RTG3D_INVALID;
    if (logSize) log[0] = 0;
    if (!ctx || !ctx->exec || !shader || !shader->source || !shader->length || shader->length > 0x7fffffffUL)
        return RTG3D_INVALID;
    if ((version != 100 && version != 300) ||
        (shader->stage != RTG3D_VERTEX_SHADER && shader->stage != RTG3D_FRAGMENT_SHADER))
        return RTG3D_UNSUPPORTED;

    struct ExecBase* SysBase = ctx->exec;
    struct DosLibrary* DOSBase = (APTR)OpenLibrary("dos.library", 37);
    if (!DOSBase) return RTG3D_UNSUPPORTED;

    char dir[28], stagePath[42], logPath[42], command[96];
    struct CompilerFile files[2] = {0};
    struct IntelShaderCache* cache = ctx->shader_cache;
    UBYTE* key = NULL;
    // Linked program keys begin with a nonzero GLSL version. CHECK uses only the compiler.
    const ULONG header[] = {0, version, shader->stage};
    ULONG key_size = sizeof(header) + shader->length;
    LONG rc;
    if (!identifyFile(DOSBase, compiler_path, &files[0])) {
        rc = compilerUnavailable(DOSBase);
        goto done;
    }

    if (cache && key_size <= SHADER_CACHE_KEY_LIMIT) {
        key = AllocVec(key_size, MEMF_ANY);
        if (key) {
            CopyMem((APTR)header, key, sizeof(header));
            CopyMem((APTR)shader->source, key + sizeof(header), shader->length);
            if (getShader(SysBase, cache, files, key, key_size, NULL, NULL)) {
                rc = RTG3D_OK;
                goto done;
            }
        }
    }

    if (!makeWorkDir(SysBase, DOSBase, dir)) {
        rc = compilerUnavailable(DOSBase);
        goto done;
    }
    text(text(stagePath, dir), shader->stage == RTG3D_VERTEX_SHADER ? "/vs.vert" : "/fs.frag");
    text(text(logPath, dir), "/check.log");
    if (!source(DOSBase, stagePath, shader)) {
        rc = compilerUnavailable(DOSBase);
    } else {
        char* p = text(command, compilerPath(ctx, DOSBase, &files[0]));
        text(text(p, version == 100 ? " CHECK100 " : " CHECK300 "), stagePath);
        LONG status = runCompiler(DOSBase, command, logSize ? logPath : NULL);
        /* intelglslc CHECK returns 3 for allocation failure and 5 for a rejected stage. */
        if (status == 0) rc = RTG3D_OK;
        else if (status == 3) rc = RTG3D_NO_MEMORY;
        else if (status == 5) rc = RTG3D_INVALID;
        else rc = status == -1 ? compilerUnavailable(DOSBase) : RTG3D_UNSUPPORTED;

        if (logSize > 1) {
            BPTR f = Open((STRPTR)logPath, MODE_OLDFILE);
            if (f) {
                ULONG used = 0;
                while (used < logSize - 1) {
                    ULONG left = logSize - 1 - used;
                    LONG n = Read(f, log + used, left > 4096 ? 4096 : left);
                    // A cache hit must never suppress warnings or a rejection.
                    if (n == 0 && !used && rc == RTG3D_OK && key) {
                        putShader(SysBase, cache, files, key, key_size, NULL, 0);
                    }
                    if (n <= 0) {
                        break;
                    }
                    used += n;
                }
                log[used] = 0;
                Close(f);
            }
        }
    }
    if (logSize) DeleteFile((STRPTR)logPath);
    DeleteFile((STRPTR)stagePath);
    DeleteFile((STRPTR)dir);
done:
    FreeVec(key);
    CloseLibrary((APTR)DOSBase);
    return rc;
}

LONG intelRTGCompile(struct RTGShaderContext* ctx,
    const struct RTG3DProgramInfo* info, UBYTE** output, ULONG* size)
{
    if (!info || info->size < offsetof(struct RTG3DProgramInfo, attribBindingCount) || !output || !size ||
        info->sourceCount != 2 || !info->sources) return RTG3D_INVALID;
    if (info->glslVersion != 100 && info->glslVersion != 300) return RTG3D_UNSUPPORTED;
    ULONG count = info->size >= sizeof(*info) ? info->attribBindingCount : 0;
    if (count && !info->attribBindings) return RTG3D_INVALID;
    const struct RTG3DShaderSource *stages[2] = {0};
    for (unsigned i=0; i<2; ++i) {
        const struct RTG3DShaderSource *s = &info->sources[i];
        if (s->stage != RTG3D_VERTEX_SHADER && s->stage != RTG3D_FRAGMENT_SHADER) return RTG3D_UNSUPPORTED;
        unsigned stage = s->stage == RTG3D_FRAGMENT_SHADER;
        if (stages[stage] || !s->source || !s->length || s->length > 0x7fffffffUL) return RTG3D_INVALID;
        stages[stage] = s;
    }
    struct ExecBase* SysBase = ctx->exec;
    struct IntelShaderCache* cache = ctx->shader_cache;
    struct DosLibrary *DOSBase = (APTR)OpenLibrary("dos.library",37);
    if (!DOSBase) return RTG3D_UNSUPPORTED;

    struct CompilerFile files[2];
    ULONG key_size = 0;
    UBYTE* key = NULL;
    BOOL haveTool = identifyFile(DOSBase, compiler_path, &files[0]);
    if (cache && haveTool && identifyFile(DOSBase, compiler_config, &files[1])) {
        key = makeKey(SysBase, info, stages, count, &key_size);
        if (key && getShader(SysBase, cache, files, key, key_size, output, size)) {
            FreeVec(key);
            CloseLibrary((APTR)DOSBase);
            return RTG3D_OK;
        }
    }

    char dir[28];
    if (!makeWorkDir(SysBase, DOSBase, dir)) {
        FreeVec(key);
        CloseLibrary((APTR)DOSBase);
        return RTG3D_INVALID;
    }
    static const char *const names[] = {"/vs.vert","/fs.frag","/bindings","/prog.igp"};
    char paths[4][42];
    for (unsigned i=0; i<4; ++i) text(text(paths[i],dir), names[i]);
    BOOL ok = source(DOSBase,paths[0],stages[0]) && source(DOSBase,paths[1],stages[1]) && bindings(DOSBase,paths[2],info,count);
    LONG rc = RTG3D_INVALID;
    if (ok) {
        char command[256];
        char* p = text(command, haveTool ? compilerPath(ctx, DOSBase, &files[0]) : compiler_path);
        p = text(text(p, info->glslVersion == 100 ? " ES100 " : " ES300 "), compiler_config);
        for (unsigned i=0; i<4; ++i) p = text(text(p," "),paths[i]);
        ok = runCompiler(DOSBase, command, NULL) == RETURN_OK;
        BPTR f = ok ? Open((STRPTR)paths[3],MODE_OLDFILE) : 0;
        if (f) {
            LONG n = Seek(f,0,OFFSET_END) >= 0 ? Seek(f,0,OFFSET_BEGINNING) : 0;
            ULONG max = INTEL_PROGRAM_LIMIT + INTEL_PROGRAM_REFLECTION_HEADER + INTEL_PROGRAM_MAX_SYMBOLS * INTEL_PROGRAM_SYMBOL_BYTES + INTEL_PROGRAM_MAX_NAMES;
            if (n > 0 && (ULONG)n <= max) {
                UBYTE *data = AllocVec(n,MEMF_PUBLIC);
                if (!data) rc = RTG3D_NO_MEMORY;
                else if (Read(f,data,n) == n) { *output = data; *size = n; rc = RTG3D_OK; }
                else FreeVec(data);
            }
            Close(f);
        }
    }
    for (unsigned i=0; i<4; ++i) DeleteFile((STRPTR)paths[i]);
    DeleteFile((STRPTR)dir);

    if (key && rc == RTG3D_OK) {
        struct CompilerFile after[2];
        struct IntelLinkedColor layout;
        struct IntelProgramReflection reflection;
        if (readIntelReflectedProgram(*output, *size, &layout, &reflection) &&
            identifyFile(DOSBase, compiler_path, &after[0]) && identifyFile(DOSBase, compiler_config, &after[1]) &&
            sameBytes(files, after, sizeof(files))) {
            putShader(SysBase, cache, files, key, key_size, *output, *size);
        }
    }
    FreeVec(key);
    CloseLibrary((APTR)DOSBase);
    return rc;
}
