/* SPDX-License-Identifier: MPL-2.0 */
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include "hardware.h"
#include <libraries/pcitags.h>
#include <proto/pcie.h>
#include <stdio.h>
#include <string.h>

struct Library* P96Base;
struct Library* PCIEBase;

static struct IntelGraphics intel;
static UBYTE* aperture;
static ULONG aperture_size;

static BOOL findBlitter(void)
{
    struct pci_dev* device = pci_find_device(0x8086, 0x5917, NULL);
    ULONG mmio = 0, bytes = 0, io = 0, io_bytes = 0;
    struct TagItem tags[] = {
        {PRM_MemoryAddr0, (ULONG)&mmio}, {PRM_MemorySize0, (ULONG)&bytes},
        {PRM_MemoryAddr4, (ULONG)&io}, {PRM_MemorySize4, (ULONG)&io_bytes},
        {PRM_MemoryAddr2, (ULONG)&aperture}, {PRM_MemorySize2, (ULONG)&aperture_size}, {TAG_DONE, 0}
    };
    if (!device || !device->owner || !device->owner->ln_Name ||
        strcmp(device->owner->ln_Name, "intelgfx.card") || GetBoardAttrsA(device, tags) != 6 ||
        (!mmio && (!io || io_bytes < 8)) || bytes < 0x130048 || !aperture) {
        return FALSE;
    }

    intel = (struct IntelGraphics){.exec = SysBase, .pci = PCIEBase, .device = device,
        .mmio = (UBYTE*)mmio, .index_port = (UBYTE*)io, .mmio_size = bytes};
    return TRUE;
}

static BOOL sequence(ULONG* value)
{
    // One page precedes the global HWS in the production BCS allocation.
    // Only observe it when the PCI owner has enabled this engine and holds GT wake.
    ULONG awake, hws, mode;
    if (!readIntelDisplay(&intel, 0x130044, &awake) || !(awake & 1) ||
        !readIntelDisplay(&intel, 0x2229c, &mode) || !(mode & (1UL << 15)) ||
        !readIntelDisplay(&intel, 0x22080, &hws) || (hws & 4095) || hws < 4096 || hws >= aperture_size) {
        return FALSE;
    }
    ULONG seq = pci_inl(aperture + hws - 4096);
    ULONG inv = pci_inl(aperture + hws - 4092);
    if ((seq || inv) && inv != ~seq) {
        return FALSE;
    }
    *value = seq;
    return TRUE;
}

enum { WIDTH = 251, HEIGHT = 149, DX = 18, DY = 12 };

// Populate every byte, including pitch padding, with a reproducible pattern.
static UBYTE sample(unsigned byte, unsigned line)
{
    return (byte * 191u + (line ^ byte) * 29u + (byte >> 3) * line) & 255;
}

static int exercise(struct BitMap* bitmap, unsigned cpp, unsigned first_row, int dx, int dy, unsigned width)
{
    unsigned height = HEIGHT - DY;
    unsigned sx = dx < 0 ? DX : 0;
    unsigned sy = dy < 0 ? DY : 0;
    unsigned tx = sx + dx;
    unsigned ty = sy + dy;
    struct RenderInfo ri;
    LONG lock = p96LockBitMap(bitmap, (UBYTE*)&ri, sizeof(ri));
    if (!lock) {
        printf("Could not lock bitmap for delta %d,%d\n", dx, dy);
        return 20;
    }
    if (!p96GetBitMapAttr(bitmap, P96BMA_ISONBOARD) || ri.BytesPerRow < (int)(WIDTH * cpp + 8)) {
        printf("Bitmap residency %lu, pitch %d; minimum pitch %u\n",
            p96GetBitMapAttr(bitmap, P96BMA_ISONBOARD), ri.BytesPerRow, WIDTH * cpp);
        p96UnlockBitMap(bitmap, lock);
        return 20;
    }
    UBYTE bytes[WIDTH * 4 + 8];
    UBYTE* pixels = (UBYTE*)ri.Memory + first_row * ri.BytesPerRow;
    unsigned line_bytes = WIDTH * cpp + 8;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned i = 0; i < line_bytes; ++i) {
            bytes[i] = sample(i, y);
        }
        CopyMem(bytes, pixels + y * ri.BytesPerRow, line_bytes);
    }
    p96UnlockBitMap(bitmap, lock);

    struct RastPort rp;
    InitRastPort(&rp);
    rp.BitMap = bitmap;
    ULONG old, completed;
    if (!sequence(&old)) {
        puts("No active Intel blitter fence");
        return 20;
    }
    ClipBlit(&rp, sx, first_row + sy, &rp, tx, first_row + ty, width, height, 0xc0);
    WaitBlit();

    lock = p96LockBitMap(bitmap, (UBYTE*)&ri, sizeof(ri));
    if (!lock) {
        printf("Could not lock bitmap for delta %d,%d\n", dx, dy);
        return 20;
    }
    pixels = (UBYTE*)ri.Memory + first_row * ri.BytesPerRow;
    int result = 0;
    for (unsigned y = 0; y < HEIGHT && !result; ++y) {
        CopyMem(pixels + y * ri.BytesPerRow, bytes, line_bytes);
        for (unsigned i = 0; i < line_bytes; ++i) {
            unsigned pixel = i / cpp;
            UBYTE expected = sample(i, y);
            if (pixel >= tx && pixel < tx + width && y >= ty && y < ty + height) {
                expected = sample(i - dx * (int)cpp, y - dy);
            }
            if (bytes[i] != expected) {
                printf("Mismatch at row %u byte %u for delta %d,%d\n", y, i, dx, dy);
                result = 10;
                break;
            }
        }
    }
    p96UnlockBitMap(bitmap, lock);
    if (!sequence(&completed) || completed == old) {
        puts("No hardware completion for public ClipBlit");
        return 20;
    }
    printf("ClipBlit %d,%d: sequence %lu -> %lu, readback %s\n", dx, dy, old, completed,
        result ? "failed" : "passed");
    return result;
}

static int exerciseFill(struct Screen* screen, unsigned cpp, unsigned first_row, UBYTE pen)
{
    struct BitMap* bitmap = screen->RastPort.BitMap;
    struct RenderInfo ri;
    LONG lock = p96LockBitMap(bitmap, (UBYTE*)&ri, sizeof(ri));
    if (!lock) {
        return 20;
    }

    UBYTE bytes[WIDTH * 4 + 8];
    unsigned line_bytes = WIDTH * cpp + 8;
    UBYTE* pixels = (UBYTE*)ri.Memory + first_row * ri.BytesPerRow;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned i = 0; i < line_bytes; ++i) {
            bytes[i] = sample(i, y);
        }
        CopyMem(bytes, pixels + y * ri.BytesPerRow, line_bytes);
    }
    p96UnlockBitMap(bitmap, lock);

    // WritePixel retains P96's software path. Its pixel supplies an independent
    // native-format reference, including CLUT lookup and packed-pixel byte order.
    struct RastPort rp;
    InitRastPort(&rp);
    rp.BitMap = bitmap;
    SetAPen(&rp, pen);
    WritePixel(&rp, WIDTH + 1, first_row);
    WaitBlit();
    lock = p96LockBitMap(bitmap, (UBYTE*)&ri, sizeof(ri));
    if (!lock) {
        return 20;
    }
    UBYTE color[4];
    CopyMem((UBYTE*)ri.Memory + first_row * ri.BytesPerRow + (WIDTH + 1) * cpp, color, cpp);
    p96UnlockBitMap(bitmap, lock);

    // Invert across the edge of the fill, then restore it. Check the
    // original alpha byte and the guard pixels after each submission.
    for (unsigned pass = 0; pass < 3; ++pass) {
        ULONG old, completed;
        if (!sequence(&old)) {
            return 20;
        }

        if (pass == 0) {
            RectFill(&rp, 13, first_row + 17, WIDTH - 14, first_row + HEIGHT - 18);
        } else {
            SetDrMd(&rp, COMPLEMENT);
            RectFill(&rp, 7, first_row + 5, WIDTH - 26, first_row + HEIGHT - 10);
        }
        WaitBlit();

        lock = p96LockBitMap(bitmap, (UBYTE*)&ri, sizeof(ri));
        if (!lock) {
            return 20;
        }

        int result = 0;
        pixels = (UBYTE*)ri.Memory + first_row * ri.BytesPerRow;
        for (unsigned y = 0; y < HEIGHT && !result; ++y) {
            CopyMem(pixels + y * ri.BytesPerRow, bytes, line_bytes);
            for (unsigned i = 0; i < line_bytes; ++i) {
                unsigned x = i / cpp;
                UBYTE expected = sample(i, y);
                if ((x >= 13 && x <= WIDTH - 14 && y >= 17 && y <= HEIGHT - 18) ||
                    (x == WIDTH + 1 && y == 0)) {
                    expected = color[i % cpp];
                }
                if (pass == 1 && x >= 7 && x <= WIDTH - 26 && y >= 5 && y <= HEIGHT - 10 && i % cpp < 3) {
                    expected ^= 0xff;
                }
                if (bytes[i] != expected) {
                    printf("Mismatch at row %u byte %u, pen %u, pass %u\n", y, i, pen, pass);
                    result = 10;
                    break;
                }
            }
        }
        p96UnlockBitMap(bitmap, lock);

        if (!sequence(&completed) || completed == old) {
            puts("No hardware completion for public RectFill");
            return 20;
        }
        printf("%s pen %u: sequence %lu -> %lu, readback %s\n", pass ? "InvertRect" : "RectFill",
            pen, old, completed, result ? "failed" : "passed");
        if (result) {
            return result;
        }
    }
    return 0;
}

int main(void)
{
    PCIEBase = OpenLibrary("pcie.library", 2);
    if (!PCIEBase || !findBlitter()) {
        puts("No Intel P96 PCI board");
        if (PCIEBase) {
            CloseLibrary(PCIEBase);
        }
        return 20;
    }
    int result = 20;
    P96Base = OpenLibrary("Picasso96API.library", 2);
    if (!P96Base) {
        CloseLibrary(PCIEBase);
        return result;
    }

    struct Screen* wb = LockPubScreen(NULL);
    if (wb) {
        ULONG id = GetVPModeID(&wb->ViewPort);
        const char* name = (const char*)p96GetModeIDAttr(id, P96IDA_BOARDNAME);
        printf("Workbench %08lx, board %s\n", id, name ? name : "unknown");
        if (p96GetModeIDAttr(id, P96IDA_ISP96) && name && !strcmp(name, "UHD620")) {
            // P96 2.x keeps ordinary undisplayed friends in system memory.
            // Attach the test rows *below* this mode's physical scanout.
            ULONG first_row = p96GetModeIDAttr(id, P96IDA_HEIGHT);
            ULONG screen_width = p96GetModeIDAttr(id, P96IDA_WIDTH);
            struct TagItem tags[] = {
                {P96SA_DisplayID, id}, {P96SA_Width, screen_width}, {P96SA_Height, first_row + HEIGHT},
                {P96SA_Depth, p96GetBitMapAttr(wb->RastPort.BitMap, P96BMA_DEPTH)}, {P96SA_Title, (ULONG)"Intel offscreen copy validation"}, {TAG_DONE, 0}
            };
            struct Screen* screen = p96OpenScreenTagList(tags);
            if (screen) {
                ScreenToFront(screen);
                struct BitMap* bm = screen->RastPort.BitMap;
                ULONG cpp = p96GetBitMapAttr(bm, P96BMA_BYTESPERPIXEL);
                ULONG height = p96GetBitMapAttr(bm, P96BMA_HEIGHT);
                printf("Viewport %ld, bitmap height %lu, format %lu, cpp %lu, VRAM %lu\n",
                    p96GetModeIDAttr(id, P96IDA_HEIGHT), height, p96GetBitMapAttr(bm, P96BMA_RGBFORMAT),
                    cpp, p96GetBitMapAttr(bm, P96BMA_ISONBOARD));
                if (screen_width >= WIDTH + 8 && first_row && height >= first_row + HEIGHT &&
                    (cpp == 1 || cpp == 2 || cpp == 4)) {
                    result = 0;
                    for (int y = -1; y <= 1 && !result; ++y) {
                        for (int x = -1; x <= 1 && !result; ++x) {
                            if (x || y) {
                                result = exercise(bm, cpp, first_row, x * DX, y * DY, WIDTH - DX);
                            }
                        }
                    }
                    if (!result) {
                        result = exercise(bm, cpp, first_row, DX, 0, DX);
                    }
                    for (UBYTE pen = 1; pen <= 3 && !result; ++pen) {
                        SetRGB32(&screen->ViewPort, pen, 0x31a5927cU * pen,
                            0xb9d32749U * pen, 0x6741c539U * pen);
                        result = exerciseFill(screen, cpp, first_row, pen);
                    }
                }
                p96CloseScreen(screen);
            } else {
                puts("p96OpenScreenTagList with offscreen rows failed");
            }
        }
        UnlockPubScreen(NULL, wb);
    }
    printf("Intel P96 offscreen copy and guard checks %s (%d)\n", result ? "failed" : "passed", result);
    CloseLibrary(P96Base);
    CloseLibrary(PCIEBase);
    return result;
}
