/* SPDX-License-Identifier: MPL-2.0 */
#include "blitter.h"
#include "fence_wait.h"
#include <boardinfo.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/pcie.h>

enum { PAGE = 4096, POLLS = 8192 };
enum { COMMAND, SCRATCH, VIDEO, NMAPS };

static unsigned pixelSize(RGBFTYPE format)
{
    switch (format) {
        case RGBFB_CLUT: return 1;
        case RGBFB_R5G6B5PC: return 2;
        case RGBFB_B8G8R8A8:
        case RGBFB_R8G8B8A8: return 4;
        default: return 0;
    }
}

static bool surface(struct BoardInfo* board, const struct RenderInfo* ri, unsigned cpp,
    WORD x, WORD y, WORD width, WORD height, struct IntelBltSurface* result)
{
    if (!ri || ri->BytesPerRow <= 0 || !cpp || x < 0 || y < 0 || width <= 0 || height <= 0 ||
        (uintptr_t)ri->Memory < (uintptr_t)board->MemoryBase) {
        return false;
    }

    uint32_t offset = (uintptr_t)ri->Memory - (uintptr_t)board->MemoryBase;
    unsigned pitch = ri->BytesPerRow;
    unsigned rows = (unsigned)y + height;
    unsigned right = (unsigned)x + width;

    if (offset >= board->MemorySize || offset % cpp || (pitch & 3) || right > pitch / cpp ||
        (rows - 1) * pitch + right * cpp > board->MemorySize - offset) {
        return false;
    }

    *result = (struct IntelBltSurface){VIDEO, offset, pitch, right, rows};
    return true;
}

static enum IntelBltCopyResult completeBlit(struct IntelBlitter* blitter, bool submitted, ULONG delay, bool small)
{
    struct ExecBase* SysBase = blitter->hardware->exec;
    enum IntelBltCopyResult result = INTEL_BLT_COPY_REJECTED;

    // Direct-access bitmap owners may immediately read or reuse these pixels.
    // Wait for the final cache flush and context retirement. After submission
    // an overlapping move cannot safely be repeated through the default vector.
    // For small transfers the timer setup and wakeup can cost more than
    // the blit. Extend only the initial poll, then use the usual backoff.
    if (submitted && pollIntelBcsQueue(&blitter->queue, &blitter->regs, small ? 512 : 32)) {
        result = INTEL_BLT_COPY_RETIRED;
    } else if (submitted) {
        struct IntelGraphics* card = blitter->hardware;
        struct IntelFenceWait wait = {0};
        ULONG last_progress = intelFenceTime(card);
        ULONG head = blitter->regs.read(blitter->regs.owner, 0x22034);
        bool try_wait = true;

        for (;;) {
            if (pollIntelBcsQueue(&blitter->queue, &blitter->regs, 32)) {
                result = INTEL_BLT_COPY_RETIRED;
                break;
            }

            ULONG now = intelFenceTime(card);

            ULONG next = blitter->regs.read(blitter->regs.owner, 0x22034);
            if (head != next) {
                last_progress = now;
                head = next;
            }
            if (now - last_progress < card->frequency) {
                if (try_wait) {
                    beginIntelFenceWait(card, &wait);
                    try_wait = false;
                    continue;
                }

                if (wait.port) {
                    armIntelFenceWait(card, &wait, delay);
                    WaitIO(&wait.timer.tr_node);

                    if (delay < 1000) {
                        delay *= 2;
                    }
                }
                continue;
            }

            if (cancelIntelBcsCopy(&blitter->engine, POLLS)) {
                result = INTEL_BLT_COPY_ABORTED;
                break;
            }
        }
        endIntelFenceWait(card, &wait);
        if (!blitter->queue.enabled) {
            closeIntelBcsEngine(&blitter->engine, POLLS);
        }
    }
    return result;
}

enum IntelBltCopyResult copyIntelBltRect(struct BoardInfo* board, const struct RenderInfo* src,
    const struct RenderInfo* dst, WORD sx, WORD sy, WORD dx, WORD dy, WORD width, WORD height, ULONG format,
    enum IntelBltSource source)
{
    struct IntelBlitter* blitter = (APTR)board->CardData[1];
    struct IntelBltSurface from, to;
    unsigned cpp = pixelSize(format);
    if (!blitter || !blitter->queue.enabled ||
        !surface(board, src, cpp, sx, sy, width, height, &from) ||
        !surface(board, dst, cpp, dx, dy, width, height, &to)) {
        return INTEL_BLT_COPY_REJECTED;
    }

    struct ExecBase* SysBase = board->ExecBase;
    struct IntelBltRect rect = {(unsigned)sx, (unsigned)sy, (unsigned)width, (unsigned)height};
    ObtainSemaphore(&board->BoardLock);
    bool submitted = submitIntelBcsCopy(&blitter->engine, COMMAND, &blitter->batch, &from, &to,
        rect, dx, dy, cpp, SCRATCH);

    // A 32-bit render target can present more bytes per timer interval
    // than a Workbench blit. Keep the existing backoff for longer waits.
    unsigned step = source == INTEL_BLT_RENDER_TARGET && cpp == 4 ? 1024U * 1024 : 128U * 1024;
    unsigned bytes = rect.width * rect.height * cpp;
    ULONG delay = 1000;
    if (bytes <= step) {
        delay = 125;
    } else if (bytes <= 2 * step) {
        delay = 250;
    } else if (bytes <= 3 * step) {
        delay = 500;
    }

    enum IntelBltCopyResult result = completeBlit(blitter, submitted, delay, bytes <= step / 4);
    ReleaseSemaphore(&board->BoardLock);
    return result;
}

static void blitRect(struct BoardInfo* board asm("a0"), struct RenderInfo* ri asm("a1"), WORD sx asm("d0"),
    WORD sy asm("d1"), WORD dx asm("d2"), WORD dy asm("d3"), WORD width asm("d4"), WORD height asm("d5"),
    UBYTE mask asm("d6"), RGBFTYPE format asm("d7"))
{
    if ((format == RGBFB_CLUT && mask != 255) ||
        copyIntelBltRect(board, ri, ri, sx, sy, dx, dy, width, height, format, INTEL_BLT_BITMAP) ==
            INTEL_BLT_COPY_REJECTED) {
        board->BlitRectDefault(board, ri, sx, sy, dx, dy, width, height, mask, format);
    }
}

static enum IntelBltCopyResult colorRect(struct BoardInfo* board, struct RenderInfo* ri, WORD x, WORD y,
    WORD width, WORD height, ULONG pen, RGBFTYPE format, enum IntelBltColorOp op)
{
    struct IntelBlitter* blitter = (APTR)board->CardData[1];
    struct IntelBltSurface to;
    unsigned cpp = pixelSize(format);

    if (!blitter || !blitter->queue.enabled || !surface(board, ri, cpp, x, y, width, height, &to)) {
        return INTEL_BLT_COPY_REJECTED;
    }

    struct ExecBase* SysBase = board->ExecBase;
    struct IntelBltRect rect = {(unsigned)x, (unsigned)y, (unsigned)width, (unsigned)height};
    ULONG color = cpp == 4 ? __builtin_bswap32(pen) : cpp == 2 ? __builtin_bswap16((UWORD)pen) : pen;

    ObtainSemaphore(&board->BoardLock);
    bool submitted = submitIntelBcsColor(&blitter->engine, COMMAND, &blitter->batch, &to, rect, cpp, op, color);
    enum IntelBltCopyResult result = completeBlit(blitter, submitted, 125, rect.width * rect.height * cpp <= 64U * 1024);
    ReleaseSemaphore(&board->BoardLock);
    return result;
}

static void fillRect(struct BoardInfo* board asm("a0"), struct RenderInfo* ri asm("a1"), WORD x asm("d0"),
    WORD y asm("d1"), WORD width asm("d2"), WORD height asm("d3"), ULONG pen asm("d4"), UBYTE mask asm("d5"),
    RGBFTYPE format asm("d7"))
{
    if ((format == RGBFB_CLUT && mask != 255) ||
        colorRect(board, ri, x, y, width, height, pen, format, INTEL_BLT_FILL) == INTEL_BLT_COPY_REJECTED) {
        board->FillRectDefault(board, ri, x, y, width, height, pen, mask, format);
    }
}

static void invertRect(struct BoardInfo* board asm("a0"), struct RenderInfo* ri asm("a1"), WORD x asm("d0"),
    WORD y asm("d1"), WORD width asm("d2"), WORD height asm("d3"), UBYTE mask asm("d4"), RGBFTYPE format asm("d7"))
{
    // Replaying an inversion after submission could undo the GPU's work.
    if (mask != 255 ||
        colorRect(board, ri, x, y, width, height, 0, format, INTEL_BLT_INVERT) == INTEL_BLT_COPY_REJECTED) {
        board->InvertRectDefault(board, ri, x, y, width, height, mask, format);
    }
}

static void blitComplete(struct BoardInfo* board asm("a0"), struct RenderInfo* src asm("a1"),
    struct RenderInfo* dst asm("a2"), WORD sx asm("d0"), WORD sy asm("d1"), WORD dx asm("d2"),
    WORD dy asm("d3"), WORD width asm("d4"), WORD height asm("d5"), UBYTE op asm("d6"), RGBFTYPE format asm("d7"))
{
    if (op != 12 ||
        copyIntelBltRect(board, src, dst, sx, sy, dx, dy, width, height, format, INTEL_BLT_BITMAP) ==
            INTEL_BLT_COPY_REJECTED) {
        board->BlitRectNoMaskCompleteDefault(board, src, dst, sx, sy, dx, dy, width, height, op, format);
    }
}

// ColdReboot leaves the GPU running. Retire our queue while its mappings
// are valid so the next driver sees an idle BCS. No timer or task waits.
static void stopBlitter(struct IntelBlitter* blitter asm("a1"))
{
    struct ExecBase* SysBase = blitter->hardware->exec;

    Disable();
    closeIntelBcsEngine(&blitter->engine, POLLS);
    Enable();
}

static void putAddress(UWORD* words, const void* address)
{
    words[0] = (ULONG)address >> 16;
    words[1] = (ULONG)address;
}

// As in intelgigabit.device, pass the instance to the hook and jump to
// the previous vector. P96 retains an initialized card until reboot.
static void installResetHook(struct IntelBlitter* blitter)
{
    struct ExecBase* SysBase = blitter->hardware->exec;
    UWORD* stub = blitter->reset_stub;

    stub[0] = 0x48e7; // movem.l d0-d1/a0-a1,-(sp)
    stub[1] = 0xc0c0;
    stub[2] = 0x227c; // movea.l #blitter,a1
    putAddress(stub + 3, blitter);
    stub[5] = 0x4eb9; // jsr stopBlitter
    putAddress(stub + 6, (const void*)stopBlitter);
    stub[8] = 0x4cdf; // movem.l (sp)+,d0-d1/a0-a1
    stub[9] = 0x0303;
    stub[10] = 0x4ef9; // jmp previous ColdReboot

    Disable();
    APTR previous = SetFunction(&SysBase->LibNode, -726, (APTR)stub);
    putAddress(stub + 11, previous);
    CacheClearU();
    Enable();
}

void installIntelBlitter(struct IntelBlitter* b, struct IntelGraphics* hardware,
    const struct IntelScanout* fb, struct BoardInfo* board)
{
    struct Library* PCIEBase = hardware->pci;
    uint16_t command = pci_read_config_word(4, hardware->device);
    if (!hardware->frequency || board->CardData[1] || !board->FillRectDefault ||
        !board->BlitRectDefault || !board->BlitRectNoMaskCompleteDefault ||
        (command & 6) != 6 || command == 0xffff || !bindIntelRcsRegisters(hardware, &b->regs)) {
        return;
    }

    // Reserve workspace beyond the three advertised framebuffers. The display
    // and software renderer keep their original memory if the region is absent.
    uint32_t first = fb->gpu_base + fb->memory_size;
    uint32_t wanted = ((fb->panel.width * 4U + 63) & ~63U) * fb->panel.height;
    wanted = (wanted + PAGE - 1) & ~(PAGE - 1U);
    b->mappings[COMMAND].address = 0x10000;
    b->mappings[COMMAND].bytes = PAGE;
    b->mappings[SCRATCH] = (struct IntelRcsMapping){0x200000, 0, wanted, true};
    b->mappings[VIDEO] = (struct IntelRcsMapping){UINT64_C(1) << 32, fb->stolen + fb->gpu_base, fb->memory_size, true};
    uint32_t tables = sizeIntelRcsTables(b->mappings, NMAPS);
    uint32_t overhead = INTEL_BCS_QUEUE_BYTES + tables + PAGE;
    if (!tables || first >= fb->data_size || overhead >= fb->data_size - first) {
        return;
    }
    uint32_t available = fb->data_size - first - overhead;
    if (wanted > available) {
        wanted = available & ~(PAGE - 1U);
    }

    unsigned bytes = 0;
    while (bytes < overhead + wanted) {
        uint32_t at = first + bytes;
        ULONG physical;
        if (!readIntelGttPage(hardware, at / PAGE, &physical) || physical != fb->stolen + at) {
            break;
        }
        bytes += PAGE;
    }
    if (bytes <= overhead || (uint64_t)fb->aperture + first + bytes > (UINT64_C(1) << 32)) {
        return;
    }

    APTR storage = ObtainPCIRegion(hardware->device, fb->aperture + first, bytes);
    if (!storage) {
        return;
    }

    struct IntelRcsRegion area = {storage, first, fb->stolen + first, INTEL_BCS_QUEUE_BYTES};
    struct IntelRcsRegion table = {area.cpu + area.bytes / 4, first + area.bytes,
        area.physical + area.bytes, tables};
    b->batch = (struct IntelRcsRegion){table.cpu + tables / 4, table.ggtt + tables, table.physical + tables, PAGE};
    b->mappings[COMMAND].physical = b->batch.physical;
    b->mappings[SCRATCH].physical = b->batch.physical + PAGE;
    b->mappings[SCRATCH].bytes = bytes - overhead;
    b->hardware = hardware;
    b->engine.power = &hardware->power;
    if (!initIntelBcsQueue(&b->queue, &area, &table, b->mappings, NMAPS, 1) ||
        !openIntelBcsEngine(&b->engine, &b->queue, &b->regs, POLLS)) {
        if (!b->queue.pinned) {
            ReleasePCIRegion(hardware->device, storage);
        }
        return;
    }

    installResetHook(b);
    board->CardData[1] = (ULONG)b;
    board->FillRect = fillRect;
    if (board->InvertRectDefault) {
        board->InvertRect = invertRect;
    }
    board->BlitRect = blitRect;
    board->BlitRectNoMaskComplete = blitComplete;
    board->Flags |= BIF_BLITTER;
}
