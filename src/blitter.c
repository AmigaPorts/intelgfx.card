/* SPDX-License-Identifier: MPL-2.0 */
#include "blitter.h"
#include "fence_wait.h"
#ifdef __amigaos4__
#include "render_board.h"
#define BLT_REG(name)
#else
#define BLT_REG(name) asm(name)
#define RENDER_EXEC(base) struct ExecBase* SysBase = (base)
#include <boardinfo.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#endif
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
    RENDER_EXEC(blitter->hardware->exec);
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

    RENDER_EXEC(board->ExecBase);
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

#ifdef __amigaos4__
// Classic RTG 53 supplies 68k default vectors even for a PPC card. Only
// rejected operations can be retried here. Replaying a submitted inversion
// or an overlapping move could corrupt the image.
static void defaultCopy(APTR callback, struct BoardInfo* board, struct RenderInfo* src, struct RenderInfo* dst,
    WORD sx, WORD sy, WORD dx, WORD dy, WORD width, WORD height, UBYTE op, RGBFTYPE format)
{
    RENDER_EXEC(board->ExecBase);
    const struct TagItem tags[] = {
        {ET_RegisterA0, (ULONG)board}, {ET_RegisterA1, (ULONG)src}, {ET_RegisterA2, (ULONG)dst},
        {ET_RegisterD0, (ULONG)sx}, {ET_RegisterD1, (ULONG)sy}, {ET_RegisterD2, (ULONG)dx},
        {ET_RegisterD3, (ULONG)dy}, {ET_RegisterD4, (ULONG)width}, {ET_RegisterD5, (ULONG)height},
        {ET_RegisterD6, op}, {ET_RegisterD7, format}, {TAG_DONE, 0}};

    Emulate(callback, tags);
}

static void defaultColor(struct BoardInfo* board, struct RenderInfo* ri, WORD x, WORD y,
    WORD width, WORD height, ULONG pen, UBYTE mask, RGBFTYPE format, bool invert)
{
    RENDER_EXEC(board->ExecBase);
    const struct TagItem tags[] = {
        {ET_RegisterA0, (ULONG)board}, {ET_RegisterA1, (ULONG)ri}, {ET_RegisterD0, (ULONG)x},
        {ET_RegisterD1, (ULONG)y}, {ET_RegisterD2, (ULONG)width}, {ET_RegisterD3, (ULONG)height},
        {ET_RegisterD4, invert ? mask : pen}, {ET_RegisterD5, mask}, {ET_RegisterD7, format}, {TAG_DONE, 0}};

    Emulate(invert ? board->InvertRectDefault : board->FillRectDefault, tags);
}
#endif

static void blitRect(struct BoardInfo* board BLT_REG("a0"), struct RenderInfo* ri BLT_REG("a1"), WORD sx BLT_REG("d0"),
    WORD sy BLT_REG("d1"), WORD dx BLT_REG("d2"), WORD dy BLT_REG("d3"), WORD width BLT_REG("d4"), WORD height BLT_REG("d5"),
    UBYTE mask BLT_REG("d6"), RGBFTYPE format BLT_REG("d7"))
{
    if ((format == RGBFB_CLUT && mask != 255) ||
        copyIntelBltRect(board, ri, ri, sx, sy, dx, dy, width, height, format, INTEL_BLT_BITMAP) ==
            INTEL_BLT_COPY_REJECTED) {
#ifdef __amigaos4__
        defaultCopy(board->BlitRectDefault, board, ri, NULL, sx, sy, dx, dy, width, height, mask, format);
#else
        board->BlitRectDefault(board, ri, sx, sy, dx, dy, width, height, mask, format);
#endif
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

    RENDER_EXEC(board->ExecBase);
    struct IntelBltRect rect = {(unsigned)x, (unsigned)y, (unsigned)width, (unsigned)height};
    ULONG color = cpp == 4 ? __builtin_bswap32(pen) : cpp == 2 ? __builtin_bswap16((UWORD)pen) : pen;

    ObtainSemaphore(&board->BoardLock);
    bool submitted = submitIntelBcsColor(&blitter->engine, COMMAND, &blitter->batch, &to, rect, cpp, op, color);
    enum IntelBltCopyResult result = completeBlit(blitter, submitted, 125, rect.width * rect.height * cpp <= 64U * 1024);
    ReleaseSemaphore(&board->BoardLock);
    return result;
}

static void fillRect(struct BoardInfo* board BLT_REG("a0"), struct RenderInfo* ri BLT_REG("a1"), WORD x BLT_REG("d0"),
    WORD y BLT_REG("d1"), WORD width BLT_REG("d2"), WORD height BLT_REG("d3"), ULONG pen BLT_REG("d4"), UBYTE mask BLT_REG("d5"),
    RGBFTYPE format BLT_REG("d7"))
{
    if ((format == RGBFB_CLUT && mask != 255) ||
        colorRect(board, ri, x, y, width, height, pen, format, INTEL_BLT_FILL) == INTEL_BLT_COPY_REJECTED) {
#ifdef __amigaos4__
        defaultColor(board, ri, x, y, width, height, pen, mask, format, false);
#else
        board->FillRectDefault(board, ri, x, y, width, height, pen, mask, format);
#endif
    }
}

static void invertRect(struct BoardInfo* board BLT_REG("a0"), struct RenderInfo* ri BLT_REG("a1"), WORD x BLT_REG("d0"),
    WORD y BLT_REG("d1"), WORD width BLT_REG("d2"), WORD height BLT_REG("d3"), UBYTE mask BLT_REG("d4"), RGBFTYPE format BLT_REG("d7"))
{
    // Replaying an inversion after submission could undo the GPU's work.
    if (mask != 255 ||
        colorRect(board, ri, x, y, width, height, 0, format, INTEL_BLT_INVERT) == INTEL_BLT_COPY_REJECTED) {
#ifdef __amigaos4__
        defaultColor(board, ri, x, y, width, height, 0, mask, format, true);
#else
        board->InvertRectDefault(board, ri, x, y, width, height, mask, format);
#endif
    }
}

static void blitComplete(struct BoardInfo* board BLT_REG("a0"), struct RenderInfo* src BLT_REG("a1"),
    struct RenderInfo* dst BLT_REG("a2"), WORD sx BLT_REG("d0"), WORD sy BLT_REG("d1"), WORD dx BLT_REG("d2"),
    WORD dy BLT_REG("d3"), WORD width BLT_REG("d4"), WORD height BLT_REG("d5"), UBYTE op BLT_REG("d6"), RGBFTYPE format BLT_REG("d7"))
{
    if (op != 12 ||
        copyIntelBltRect(board, src, dst, sx, sy, dx, dy, width, height, format, INTEL_BLT_BITMAP) ==
            INTEL_BLT_COPY_REJECTED) {
#ifdef __amigaos4__
        defaultCopy(board->BlitRectNoMaskCompleteDefault, board, src, dst, sx, sy, dx, dy,
            width, height, op, format);
#else
        board->BlitRectNoMaskCompleteDefault(board, src, dst, sx, sy, dx, dy, width, height, op, format);
#endif
    }
}

#ifdef __amigaos4__
static ULONG stopBlitter(struct ExceptionContext* context, struct ExecBase* sys, APTR data)
{
    (void)context;
    (void)sys;
    struct IntelBlitter* blitter = data;

    // Exec invokes reset callbacks with interrupts disabled. Never wait for
    // a task or timer here. Retain the mappings if retirement times out.
    closeIntelBcsEngine(&blitter->engine, POLLS);
    return 0;
}
#else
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

#endif

void installIntelBlitter(struct IntelBlitter* b, struct IntelGraphics* hardware,
    const struct IntelScanout* fb, struct BoardInfo* board)
{
    INTEL_PCI(hardware);
    uint16_t command = pci_read_config_word(4, hardware->device);
    if (!hardware->frequency || board->CardData[1] || !board->FillRectDefault ||
        !board->BlitRectDefault || !board->BlitRectNoMaskCompleteDefault ||
        (command & 6) != 6 || command == 0xffff || !bindIntelRcsRegisters(hardware, &b->regs)) {
        return;
    }

#ifdef __amigaos4__
    RENDER_EXEC(hardware->exec);
    if (IsNative(board->FillRectDefault) || IsNative(board->BlitRectDefault) ||
        IsNative(board->BlitRectNoMaskCompleteDefault)) {
        return;
    }
#endif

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
#ifdef __amigaos4__
    // Register before the engine can own storage. A failed reset can leave
    // the queue pinned even if opening it did not complete.
    b->reset.is_Node.ln_Type = NT_INTERRUPT;
    b->reset.is_Node.ln_Name = "intelgfx.card";
    b->reset.is_Code = (APTR)stopBlitter;
    b->reset.is_Data = b;
    if (!AddResetCallback(&b->reset)) {
        ReleasePCIRegion(hardware->device, storage);
        return;
    }
#endif
    if (!initIntelBcsQueue(&b->queue, &area, &table, b->mappings, NMAPS, 1) ||
        !openIntelBcsEngine(&b->engine, &b->queue, &b->regs, POLLS)) {
        if (!b->queue.pinned) {
#ifdef __amigaos4__
            RemResetCallback(&b->reset);
            // Do not leave a failed acquisition pointing into a released BAR.
            if (b->queue.storage.cpu) {
                releaseIntelBcsQueue(&b->queue);
            }
#endif
            ReleasePCIRegion(hardware->device, storage);
        }
        return;
    }

#ifndef __amigaos4__
    installResetHook(b);
#endif
    board->CardData[1] = (ULONG)b;
    board->FillRect = fillRect;
#ifdef __amigaos4__
    if (board->InvertRectDefault && !IsNative(board->InvertRectDefault)) {
#else
    if (board->InvertRectDefault) {
#endif
        board->InvertRect = invertRect;
    }
    board->BlitRect = blitRect;
    board->BlitRectNoMaskComplete = blitComplete;
    board->Flags |= BIF_BLITTER;
}
