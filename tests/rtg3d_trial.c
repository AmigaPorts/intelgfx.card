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

static BOOL probeBitmap(struct BitMap* bitmap, ULONG row, BOOL fill)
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
    for (unsigned y = 0; y < DY + HEIGHT + 3; ++y) {
        UBYTE* pixels = (UBYTE*)surface.Memory + (row + y) * surface.BytesPerRow;
        if (fill) {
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
            BOOL inner = x >= DX + X && x < DX + X + W && localY >= Y && localY < Y + H;
            mismatches += pixels[b] != (inner ? red : blue)[b % cpp];
        }
    }

    p96UnlockBitMap(bitmap, lock);
    if (!fill) {
        printf("%u rendered pixels, %u pixel/guard mismatches.\n", WIDTH * HEIGHT, mismatches);
    }
    return !mismatches;
}

#define CHECK(test) do { if (!(test)) { printf("Failed %s\n", #test); goto cleanup; } } while (0)

static int exercise(struct BitMap* bitmap, ULONG mode, ULONG row)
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
    CHECK(probeBitmap(bitmap, row, TRUE));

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
    CHECK(probeBitmap(bitmap, row, FALSE));
    result = 0;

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
    if (argc > 2) {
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
                result = exercise(bitmap, mode, row);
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
