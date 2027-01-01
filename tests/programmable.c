/* SPDX-License-Identifier: MPL-2.0 */
#include <intelgfx/program.h>
#ifdef __amigaos4__
#include <interfaces/intelgfx.h>
#include <proto/Picasso96API.h>
#else
#include <proto/intelgfx.h>
#include <proto/Picasso96.h>
#include <boardinfo.h>
#endif
#include <proto/exec.h>
#include <proto/intuition.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Library* IntelGfxBase;
struct Library* P96Base;
#ifdef __amigaos4__
struct P96IFace* IP96;
struct IntuitionIFace* IIntuition;
#endif

enum { WIDTH = 64, HEIGHT = 48, DEST_WIDTH = 80, DEST_HEIGHT = 64, DEST_X = 3, DEST_Y = 5 };

static bool reflectedSlots(const struct IntelProgramReflection* reflection, unsigned* position, unsigned* uv)
{
    *position = *uv = 2;
    for (unsigned i = 0; i < reflection->count; ++i) {
        struct IntelProgramSymbol symbol;
        if (!getIntelProgramSymbol(reflection, i, &symbol)) {
            return false;
        }
        if (symbol.kind == INTEL_PROGRAM_ATTRIBUTE && symbol.placement[0] < 2) {
            if (!strcmp(symbol.name, "position")) {
                *position = symbol.placement[0];
            }
            if (!strcmp(symbol.name, "uv")) {
                *uv = symbol.placement[0];
            }
        }
    }
    return *position < 2 && *uv < 2 && *position != *uv;
}

static unsigned countMismatches(const struct RenderInfo* surface)
{
    static const UBYTE red_bgra[] = {0, 0, 255, 255}, red_rgba[] = {255, 0, 0, 255};
    static const UBYTE green[] = {0, 255, 0, 255};
    static const UBYTE red_565[] = {0, 248}, green_565[] = {224, 7};
    unsigned cpp = surface->RGBFormat == RGBFB_R5G6B5PC ? 2 : 4;
    const UBYTE* red = surface->RGBFormat == RGBFB_R8G8B8A8 ? red_rgba : red_bgra;
    const UBYTE* green_pixel = green;
    if (cpp == 2) {
        red = red_565;
        green_pixel = green_565;
    }

    unsigned mismatches = 0;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        const UBYTE* row = (const UBYTE*)surface->Memory + y * surface->BytesPerRow;
        for (unsigned x = 0; x < WIDTH; ++x) {
            const UBYTE* expect = x < WIDTH / 2 ? red : green_pixel;
            mismatches += memcmp(row + x * cpp, expect, cpp) != 0;
        }
    }
    return mismatches;
}

static struct RenderInfo copyView(const struct RenderInfo* dest)
{
    unsigned cpp = dest->RGBFormat == RGBFB_R5G6B5PC ? 2 : 4;
    struct RenderInfo view = *dest;
    view.Memory = (UBYTE*)dest->Memory + DEST_Y * dest->BytesPerRow + DEST_X * cpp;
    return view;
}

static unsigned countCopyGuardMismatches(const struct RenderInfo* dest)
{
    unsigned cpp = dest->RGBFormat == RGBFB_R5G6B5PC ? 2 : 4;
    unsigned mismatches = 0;
    for (unsigned y = 0; y < DEST_HEIGHT; ++y) {
        const UBYTE* row = (const UBYTE*)dest->Memory + y * dest->BytesPerRow;
        for (unsigned b = 0; b < (unsigned)dest->BytesPerRow; ++b) {
            if (y < DEST_Y || y >= DEST_Y + HEIGHT || b < DEST_X * cpp || b >= (DEST_X + WIDTH) * cpp) {
                mismatches += row[b] != 0x7d;
            }
        }
    }
    return mismatches;
}

static int verifyClears(const struct Intel3DInterface* api, struct Intel3DContext* context,
    const struct RenderInfo* dest)
{
    enum { X = 13, Y = 7, W = 31, H = 17 };
    memset(dest->Memory, 0x7d, DEST_HEIGHT * dest->BytesPerRow);
    uint64_t blue = api->clearColor(context, 0, 0, WIDTH, HEIGHT, 0x0000ffff);
    uint64_t green = api->clearColor(context, X, Y, W, H, 0x00ff00ff);

    struct RenderInfo pending;
    if (!blue || blue != green || api->clearColor(context, 1, 0, WIDTH, HEIGHT, 0xff0000ff) ||
        api->target(context, &pending) || !api->present(context, dest, 0, 0, DEST_X, DEST_Y, WIDTH, HEIGHT) ||
        api->status(context, green) != INTEL_3D_RETIRED) {
        puts("Could not queue and present the ordered color clears.");
        return 20;
    }

    struct RenderInfo view = copyView(dest);
    static const UBYTE blue_bgra[] = {255, 0, 0, 255}, blue_rgba[] = {0, 0, 255, 255};
    static const UBYTE green_rgba[] = {0, 255, 0, 255};
    static const UBYTE blue_565[] = {31, 0}, green_565[] = {224, 7};
    unsigned cpp = view.RGBFormat == RGBFB_R5G6B5PC ? 2 : 4;
    const UBYTE* blue_pixel = cpp == 2 ? blue_565 : view.RGBFormat == RGBFB_R8G8B8A8 ? blue_rgba : blue_bgra;
    const UBYTE* green_pixel = cpp == 2 ? green_565 : green_rgba;
    unsigned mismatches = countCopyGuardMismatches(dest);
    for (unsigned y = 0; y < HEIGHT; ++y) {
        const UBYTE* row = (const UBYTE*)view.Memory + y * view.BytesPerRow;
        for (unsigned x = 0; x < WIDTH; ++x) {
            const UBYTE* expected = x >= X && x < X + W && y >= Y && y < Y + H ? green_pixel : blue_pixel;
            mismatches += memcmp(row + x * cpp, expected, cpp) != 0;
        }
    }
    printf("Two queued Intel color clears in one fence. Copy and guard checks: %u mismatches.\n", mismatches);
    return mismatches ? 20 : 0;
}

static int verify(const struct Intel3DInterface* api, struct Intel3DContext* context,
    const struct RenderInfo* dest, const char* path)
{
    FILE* file = fopen(path, "rb");
    if (!file) {
        return 20;
    }

    static UBYTE binary[INTEL_PROGRAM_REFLECTION_HEADER + INTEL_PROGRAM_HEAP +
        INTEL_PROGRAM_MAX_SYMBOLS * INTEL_PROGRAM_SYMBOL_BYTES + INTEL_PROGRAM_MAX_NAMES + 1];
    size_t size = fread(binary, 1, sizeof(binary), file);
    bool complete = !ferror(file) && feof(file);
    fclose(file);

    struct IntelLinkedColor native;
    struct IntelProgramReflection reflection;
    unsigned position, uv;
    if (!complete || !readIntelReflectedProgram(binary, size, &native, &reflection) ||
        native.vertex_element_count != 2 || native.uniform_words[0] != 16 ||
        native.uniform_words[1] != 8 || native.texture_count != 1 || !reflectedSlots(&reflection, &position, &uv)) {
        puts("Unexpected test shader metadata.");
        return 20;
    }

    struct Intel3DProgram* program = api->createProgram(context, binary, size);
    FLOAT attributes[3][2][4] = {0};
    for (unsigned i = 0; i < 3; ++i) {
        attributes[i][position][0] = i == 1 ? 3.0f : -1.0f;
        attributes[i][position][1] = i == 2 ? 3.0f : -1.0f;
        attributes[i][position][3] = 1.0f;
        attributes[i][uv][3] = 1.0f;
    }
    struct Intel3DVertices* vertices = api->uploadVertices(context, &attributes[0][0][0], 3, 2);
    UBYTE texels[] = {
        255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255
    };
    struct Intel3DImage* image = api->uploadImage(context, texels, 2, 2, 8);
    if (!program || !vertices || !image) {
        puts("Resource upload failed.");
        return 20;
    }

    memset(binary, 0xa5, size);
    memset(attributes, 0xa5, sizeof(attributes));
    memset(texels, 0, sizeof(texels));

    struct RenderInfo target;
    if (!api->target(context, &target)) {
        return 20;
    }
    memset(target.Memory, 0x55, target.BytesPerRow * HEIGHT);

    static const uint32_t transform[] = {
        0x3f800000, 0, 0, 0,
        0, 0x3f800000, 0, 0,
        0, 0, 0x3f800000, 0,
        0, 0, 0, 0x3f800000
    };
    _Alignas(4) struct {
        UWORD padding;
        uint32_t words[8];
    } channels = {0};
    const struct Intel3DSampler sampler = {image, INTEL_3D_REPEAT, INTEL_3D_REPEAT, FALSE, FALSE};
    struct Intel3DDraw draw = {
        .program = program, .vertices = vertices, .samplers = &sampler,
        .uniforms = {transform, channels.words}, .uniform_words = {16, 8}, .count = 3, .sampler_count = 1, .y1 = HEIGHT
    };

    uint64_t tickets[4];
    for (unsigned i = 0; i < 4; ++i) {
        draw.x0 = i * WIDTH / 4;
        draw.x1 = (i + 1U) * WIDTH / 4;
        channels.words[4] = i < 2 ? 0 : 0x3f800000;
        tickets[i] = api->queue(context, &draw);
        if (!tickets[i]) {
            printf("Draw %u rejected (target format %lu, uniform alignment %lu/%lu).\n", i,
                (ULONG)target.RGBFormat, (ULONG)((uintptr_t)transform & 3U),
                (ULONG)((uintptr_t)channels.words & 3U));
            return 20;
        }
    }

    api->deleteImage(context, image);
    api->deleteVertices(context, vertices);
    api->deleteProgram(context, program);
    channels.words[4] = 0x7f800000;
    if (api->present(context, dest, 1, 0, DEST_X, DEST_Y, WIDTH, HEIGHT) ||
        api->target(context, &target) ||
        !api->present(context, dest, 0, 0, DEST_X, DEST_Y, WIDTH, HEIGHT) ||
        api->status(context, tickets[3]) != INTEL_3D_RETIRED || !api->target(context, &target)) {
        puts("Target visibility, bounds validation or presentation failed.");
        return 20;
    }

    unsigned mismatches = countMismatches(&target);
    struct RenderInfo view = copyView(dest);
    unsigned copy_mismatches = countMismatches(&view) + countCopyGuardMismatches(dest);
    printf("%u pixels checked, %u mismatches. Four draws in %u fences.\n",
        WIDTH * HEIGHT, mismatches, tickets[0] == tickets[1] && tickets[2] == tickets[3] ? 2 : 4);
    printf("Intel presentation copy and guard checks: %u mismatches.\n", copy_mismatches);
    if (mismatches || copy_mismatches || tickets[0] != tickets[1] || tickets[2] != tickets[3] ||
        tickets[0] == tickets[2]) {
        return 20;
    }
    return verifyClears(api, context, dest);
}

int main(int argc, char** argv)
{
    if (argc != 2) {
        puts("Usage: Intel3DSmoke <linked shader>");
        return 20;
    }

    P96Base = OpenLibrary("Picasso96API.library", 2);
    IntelGfxBase = OpenLibrary("intelgfx.card", 1);
#ifdef __amigaos4__
    struct Library* intuition = OpenLibrary("intuition.library", 50);
    IIntuition = intuition ? (APTR)GetInterface(intuition, "main", 1, NULL) : NULL;
    IP96 = P96Base ? (APTR)GetInterface(P96Base, "main", 1, NULL) : NULL;
    struct IntelGfxIFace* card = IntelGfxBase ? (APTR)GetInterface(IntelGfxBase, "main", 2, NULL) : NULL;
    struct Screen* screen = IP96 && IIntuition ? LockPubScreen(NULL) : NULL;
    bool available = card != NULL;
#else
    struct Screen* screen = P96Base ? LockPubScreen(NULL) : NULL;
    bool available = IntelGfxBase && IntelGfxBase->lib_NegSize >= 42 &&
        (IntelGfxBase->lib_Version > 1 || IntelGfxBase->lib_Revision >= 1);
#endif
    int result = 20;
    if (screen && available) {
#ifdef __amigaos4__
        const struct Intel3DInterface* api = card->GetIntel3DInterface(INTEL_3D_INTERFACE_VERSION);
        const struct Intel3DInterface* newer = card->GetIntel3DInterface(INTEL_3D_INTERFACE_VERSION + 1);
#else
        const struct Intel3DInterface* api = GetIntel3DInterface(INTEL_3D_INTERFACE_VERSION);
        const struct Intel3DInterface* newer = GetIntel3DInterface(INTEL_3D_INTERFACE_VERSION + 1);
#endif
        if (api && api->version == INTEL_3D_INTERFACE_VERSION && api->size >= sizeof(*api) && !newer) {
            struct RenderInfo surface;
            struct BitMap* bitmap = screen->RastPort.BitMap;
#ifdef __amigaos4__
            // OS4.1 graphics.library 53 predates LockBitMapTagList (v54).
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
            LONG lock = p96LockBitMap(bitmap, (UBYTE*)&surface, sizeof(surface));
            if (lock) {
                struct Intel3DContext* context = api->open(IntelGfxBase, &surface, WIDTH, HEIGHT);
                struct Intel3DContext* dest = context ?
                    api->open(IntelGfxBase, &surface, DEST_WIDTH, DEST_HEIGHT) : NULL;
                p96UnlockBitMap(bitmap, lock);
#ifdef __amigaos4__
#pragma GCC diagnostic pop
#endif

                struct RenderInfo destination;
                if (dest && api->target(dest, &destination)) {
                    memset(destination.Memory, 0x7d, DEST_HEIGHT * destination.BytesPerRow);
                    result = verify(api, context, &destination, argv[1]);
                } else {
                    printf("Could not open the 3D surfaces on format %lu.\n", (ULONG)surface.RGBFormat);
                }

                if (dest && !api->close(dest)) {
                    puts("Destination could not be retired.");
                    result = 20;
                }
                if (context) {
                    if (!api->close(context)) {
                        puts("Context could not be retired.");
                        result = 20;
                    }
                }
            }
        }
    } else {
        puts("The active Intel card has no programmable interface.");
    }

    if (screen) {
        UnlockPubScreen(NULL, screen);
    }
#ifdef __amigaos4__
    if (card) {
        DropInterface((struct Interface*)card);
    }
    if (IP96) {
        DropInterface((struct Interface*)IP96);
    }
    if (IIntuition) {
        DropInterface((struct Interface*)IIntuition);
    }
    if (intuition) {
        CloseLibrary(intuition);
    }
#endif
    if (IntelGfxBase) {
        CloseLibrary(IntelGfxBase);
    }
    if (P96Base) {
        CloseLibrary(P96Base);
    }
    return result;
}
