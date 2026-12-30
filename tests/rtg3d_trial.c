/* SPDX-License-Identifier: MPL-2.0 */
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <proto/intelgfx.h>
#include <proto/rtg3d.h>

#include <stdio.h>
#include <string.h>

struct Library* IntelGfxBase;
struct Library* P96Base;
struct Library* RTG3DBase;

enum { WIDTH = 64, HEIGHT = 48, X = 13, Y = 7, W = 31, H = 17, DX = 3, DY = 4 };

enum Pattern { FILL_GUARDS, CLEARED, TEXTURE_A, TEXTURE_B };

static BOOL probeBitmap(struct BitMap* bitmap, ULONG row, enum Pattern pattern)
{
    struct RenderInfo surface;
    LONG lock = p96LockBitMap(bitmap, (UBYTE*)&surface, sizeof(surface));
    if (!lock) {
        return FALSE;
    }

    unsigned mismatches = 0;
    unsigned cpp = p96GetBitMapAttr(bitmap, P96BMA_BYTESPERPIXEL);
    if (cpp != 4 || surface.RGBFormat != RGBFB_B8G8R8A8 || surface.BytesPerRow < (DX + WIDTH + 8) * (int)cpp) {
        p96UnlockBitMap(bitmap, lock);
        return FALSE;
    }

    static const UBYTE red[] = {0, 0, 255, 255}, blue[] = {255, 0, 0, 255};
    // Expected BGRA pixels in GL order, starting at the lower left.
    static const UBYTE corners[][4] = {
        {255, 0, 0, 79}, {0, 255, 255, 113}, {0, 0, 255, 177}, {0, 255, 0, 255}
    };
    for (unsigned y = 0; y < DY + HEIGHT + 3; ++y) {
        UBYTE* pixels = (UBYTE*)surface.Memory + (row + y) * surface.BytesPerRow;
        if (pattern == FILL_GUARDS) {
            memset(pixels, 0x7d, surface.BytesPerRow);
            continue;
        }

        for (unsigned b = 0; b < (unsigned)surface.BytesPerRow; ++b) {
            unsigned x = b / cpp;
            if (y < DY || y >= DY + HEIGHT || x < DX || x >= DX + WIDTH) {
                mismatches += pixels[b] != 0x7d;
                continue;
            }

            unsigned localY = HEIGHT - 1 - (y - DY);
            const UBYTE* expected;
            if (pattern == CLEARED) {
                BOOL inner = x >= DX + X && x < DX + X + W && localY >= Y && localY < Y + H;
                expected = inner ? red : blue;
            } else {
                unsigned corner = 2 * (localY >= HEIGHT / 2) + (x - DX >= WIDTH / 2);
                expected = corners[pattern == TEXTURE_A ? corner : 3 - corner];
            }
            mismatches += pixels[b] != expected[b % cpp];
        }
    }

    p96UnlockBitMap(bitmap, lock);
    if (pattern != FILL_GUARDS) {
        printf("%u rendered pixels, %u pixel/guard mismatches.\n", WIDTH * HEIGHT, mismatches);
    }
    return !mismatches;
}

#define CHECK(test) do { if (!(test)) { printf("Failed %s\n", #test); goto cleanup; } } while (0)

static int checkTexture(const struct RTG3DBinding* binding, struct RTG3DPresentInfo* present,
    ULONG row, RTG3DFence previous)
{
    const struct RTG3DOperations* ops = binding->operations;
    APTR context = binding->context;
    RTG3DHandle program = 0, buffer = 0, images[2] = {0};
    int result = 20;

    static const char vertex[] =
        "#version 300 es\nlayout(location=0) in vec2 pos; out vec2 uv;\n"
        "void main() { gl_Position = vec4(pos, 0.0, 1.0); uv = pos * 0.5 + 0.5; }\n";
    static const char fragment[] =
        "#version 300 es\nprecision mediump float; uniform sampler2D tex; in vec2 uv; out vec4 color;\n"
        "void main() { color = texture(tex, uv); }\n";
    const struct RTG3DShaderSource sources[] = {
        {RTG3D_VERTEX_SHADER, sizeof(vertex) - 1, vertex},
        {RTG3D_FRAGMENT_SHADER, sizeof(fragment) - 1, fragment}
    };
    const struct RTG3DProgramInfo info = {
        .size = sizeof(info), .sourceCount = 2, .sources = sources, .glslVersion = 300
    };
    LONG status = ops->createProgram(context, &info, &program);
    if (status != RTG3D_OK) {
        printf("Texture shader link failed (%ld). Check LIBS:intelgfx/intelglslc and kbl.json.\n", status);
        goto cleanup;
    }

    struct RTG3DReflection sampler = {.size = sizeof(sampler)};
    char name[16];
    CHECK(ops->reflect(context, program, RTG3D_UNIFORM, 0, name, sizeof(name), &sampler) == RTG3D_OK);
    CHECK(!strcmp(name, "tex") && sampler.location >= 0);

    static const FLOAT vertices[][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    const struct RTG3DResourceInfo vertexInfo = {
        .size = sizeof(vertexInfo), .kind = RTG3D_BUFFER, .byteSize = sizeof(vertices)
    };
    CHECK(ops->createResource(context, &vertexInfo, &buffer) == RTG3D_OK);
    const struct RTG3DTransfer vertexUpload = {
        .size = sizeof(vertexUpload), .resource = buffer, .byteCount = sizeof(vertices), .data = (APTR)vertices
    };
    CHECK(ops->upload(context, &vertexUpload) == RTG3D_OK);

    // Two RGBA8 textures with distinct colours and alpha in every quadrant.
    static const UBYTE pixels[][16] = {
        {0, 0, 255, 79, 255, 255, 0, 113, 255, 0, 0, 177, 0, 255, 0, 255},
        {0, 255, 0, 255, 255, 0, 0, 177, 255, 255, 0, 113, 0, 0, 255, 79}
    };
    const struct RTG3DResourceInfo imageInfo = {
        .size = sizeof(imageInfo), .kind = RTG3D_IMAGE, .width = 2, .height = 2, .levels = 1, .format = 0x8058
    };
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(ops->createResource(context, &imageInfo, &images[i]) == RTG3D_OK);
        const struct RTG3DTransfer upload = {
            .size = sizeof(upload), .resource = images[i], .width = 2, .height = 2,
            .rowBytes = 8, .byteCount = sizeof(pixels[i]), .data = (APTR)pixels[i]
        };
        CHECK(ops->upload(context, &upload) == RTG3D_OK);
    }

    const struct RTG3DVertexAttrib attribute = {
        .buffer = buffer, .stride = sizeof(vertices[0]), .components = 2, .type = 0x1406
    };
    const ULONG unit = 0;
    const struct RTG3DUniform uniform = {
        .location = sampler.location, .elements = 1, .byteCount = sizeof(unit), .values = &unit
    };
    struct RTG3DTextureBinding texture = {
        .unit = unit, .minFilter = 0x2600, .magFilter = 0x2600, .wrapS = 0x812f, .wrapT = 0x812f
    };
    const struct RTG3DBindings inputs = {
        .size = sizeof(inputs), .attribCount = 1, .attribs = &attribute, .uniformCount = 1,
        .uniforms = &uniform, .textureCount = 1, .textures = &texture
    };
    const struct RTG3DRasterState raster = {
        .size = sizeof(raster), .viewport = {0, 0, WIDTH, HEIGHT}, .depthFar = 1,
        .frontFace = 0x0901, .colorWriteMask = 15
    };
    const struct RTG3DCommand draw = {
        .size = sizeof(draw), .kind = RTG3D_DRAW, .data.draw = {
            .program = program, .bindings = &inputs, .raster = &raster,
            .primitive = 4, .count = 3, .instanceCount = 1
        }
    };

    // Both images are resident. Changing just the binding must replace every pixel.
    for (unsigned i = 0; i < 2; ++i) {
        texture.image = images[i];
        RTG3DFence rendered = 0, shown = 0;
        CHECK(ops->submit(context, &draw, 1, &rendered) == RTG3D_OK && rendered > previous);
        present->after = rendered;
        CHECK(ops->present(context, present, &shown) == RTG3D_OK && shown > rendered);
        CHECK(ops->wait(context, shown) == RTG3D_OK);
        CHECK(probeBitmap(present->bitmap, row, i ? TEXTURE_B : TEXTURE_A));
        previous = shown;
    }
    result = 0;

cleanup:
    for (unsigned i = 0; i < 2; ++i) {
        if (images[i]) {
            ops->destroyResource(context, images[i]);
        }
    }
    if (buffer) {
        ops->destroyResource(context, buffer);
    }
    if (program) {
        ops->destroyProgram(context, program);
    }
    return result;
}

static int exercise(struct BitMap* bitmap, ULONG mode, ULONG row, BOOL textured)
{
    int result = 20;
    BOOL registered = FALSE;
    APTR memory = (APTR)p96GetBitMapAttr(bitmap, P96BMA_BOARDMEMBASE);
    struct RTG3DOpenInfo open = {
        .size = sizeof(open), .abiVersion = RTG3D_ABI_VERSION, .bitmap = bitmap, .modeID = mode,
        .drawableWidth = WIDTH, .drawableHeight = HEIGHT
    };
    struct RTG3DBinding binding = {.size = sizeof(binding), .abiVersion = RTG3D_ABI_VERSION};
    struct RTG3DCommand clears[] = {
        {.size = sizeof(struct RTG3DCommand), .kind = RTG3D_CLEAR, .data.clear = {
            .rect = {0, 0, WIDTH, HEIGHT}, .mask = 0x4000, .color = {0, 0, 1, 1}, .colorWriteMask = 15
        }},
        {.size = sizeof(struct RTG3DCommand), .kind = RTG3D_CLEAR, .data.clear = {
            .rect = {X, Y, W, H}, .mask = 0x4000, .color = {1, 0, 0, 1}, .colorWriteMask = 15
        }}
    };

    CHECK(memory);
    // The installed card registers at startup. A separate trial registry
    // still needs its own registration for the lifetime of this test.
    LONG status = RTG3DOpen(&open, &binding);
    if (status == RTG3D_NO_PROVIDER) {
        CHECK(IntelTrialRegistration(RTG3DBase, memory, 1) == RTG3D_OK);
        registered = TRUE;
        status = RTG3DOpen(&open, &binding);
    }

    CHECK(status == RTG3D_OK);
    if (registered) {
        CHECK(IntelTrialRegistration(RTG3DBase, memory, 0) == RTG3D_BUSY);
    }
    CHECK(probeBitmap(bitmap, row, FILL_GUARDS));

    const struct RTG3DOperations* ops = binding.operations;
    struct RTG3DCaps caps = {.size = sizeof(caps)};
    CHECK(ops->getCaps(binding.context, &caps) == RTG3D_OK);
    CHECK(caps.maxImageWidth >= WIDTH && caps.maxImageHeight >= HEIGHT);

    RTG3DFence renderFence = 0, presentFence = 0;
    clears[1].data.clear.rect.height = HEIGHT;
    CHECK(ops->submit(binding.context, clears, 2, &renderFence) == RTG3D_INVALID && !renderFence);
    clears[1].data.clear.rect.height = H;
    CHECK(ops->submit(binding.context, clears, 2, &renderFence) == RTG3D_OK && renderFence);

    LONG immediate = ops->poll(binding.context, renderFence);
    printf("Submit returned fence %lu, immediate poll %ld.\n", renderFence, immediate);
    CHECK(immediate == RTG3D_OK || immediate == RTG3D_BUSY);
    struct RTG3DPresentInfo present = {
        .size = sizeof(present), .bitmap = bitmap, .sourceRect = {0, 0, WIDTH, HEIGHT},
        .destX = DX, .destY = row + DY, .after = renderFence
    };
    CHECK(ops->present(binding.context, &present, &presentFence) == RTG3D_OK && presentFence > renderFence);
    CHECK(ops->wait(binding.context, presentFence) == RTG3D_OK);
    CHECK(probeBitmap(bitmap, row, CLEARED));
    result = textured ? checkTexture(&binding, &present, row, presentFence) : 0;

cleanup:
    RTG3DClose(&binding);
    if (registered && IntelTrialRegistration(RTG3DBase, memory, 0) != RTG3D_OK) {
        result = 20;
    }
    return result;
}

static ULONG findIntelMode(void)
{
    ULONG mode = INVALID_ID;
    while ((mode = NextDisplayInfo(mode)) != (ULONG)INVALID_ID) {
        if (!p96GetModeIDAttr(mode, P96IDA_ISP96) || ModeNotAvailable(mode)) {
            continue;
        }

        const char* board = (APTR)p96GetModeIDAttr(mode, P96IDA_BOARDNAME);
        if (board && !strcmp(board, "UHD620") && p96GetModeIDAttr(mode, P96IDA_DEPTH) == 32) {
            break;
        }
    }
    return mode;
}

int main(int argc, char** argv)
{
    BOOL textured = argc > 1 && !strcmp(argv[argc - 1], "TEXTURE");
    if (textured) {
        --argc;
    }
    if (argc > 2) {
        puts("Usage: IntelRTGTrial [registry] [TEXTURE]");
        return 20;
    }

    P96Base = OpenLibrary("Picasso96API.library", 2);
    IntelGfxBase = OpenLibrary("intelgfx.card", 1);
    RTG3DBase = OpenLibrary(argc == 2 ? argv[1] : "rtg3d.library", 1);
    struct Screen* wb = P96Base ? LockPubScreen(NULL) : NULL;
    int result = 20;

    if (wb && IntelGfxBase && RTG3DBase) {
        ULONG mode = findIntelMode();
        if (mode == (ULONG)INVALID_ID) {
            puts("No available 32-bit Intel screen mode.");
            goto cleanup;
        }

        ULONG row = p96GetModeIDAttr(mode, P96IDA_HEIGHT);
        struct TagItem args[] = {
            {P96SA_DisplayID, mode}, {P96SA_Width, p96GetModeIDAttr(mode, P96IDA_WIDTH)},
            {P96SA_Height, row + DY + HEIGHT + 3}, {P96SA_Depth, 32},
            {P96SA_Title, (ULONG)"Intel RTG3D offscreen test"}, {TAG_DONE, 0}
        };
        struct Screen* screen = p96OpenScreenTagList(args);
        if (screen) {
            ScreenToFront(screen);
            struct BitMap* bitmap = screen->RastPort.BitMap;
            if (row && p96GetBitMapAttr(bitmap, P96BMA_HEIGHT) >= row + DY + HEIGHT + 3 &&
                p96GetBitMapAttr(bitmap, P96BMA_ISONBOARD)) {
                result = exercise(bitmap, mode, row, textured);
            }
            p96CloseScreen(screen);
        } else {
            puts("Could not allocate the offscreen test rows.");
        }
    } else {
        puts("Could not open the trial card, registry or Picasso96 screen.");
    }

cleanup:
    if (wb) {
        UnlockPubScreen(NULL, wb);
    }
    if (RTG3DBase) {
        CloseLibrary(RTG3DBase);
    }
    if (IntelGfxBase) {
        CloseLibrary(IntelGfxBase);
    }
    if (P96Base) {
        CloseLibrary(P96Base);
    }
    return result;
}
