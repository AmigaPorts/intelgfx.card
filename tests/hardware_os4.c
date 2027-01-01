/* SPDX-License-Identifier: MPL-2.0 */
// OS4 guest test. Model the PCI board and forward timer operations to Exec.
#undef __USE_INLINE__
#include "os4/board.h"
#include "render_memory.h"
#include <interfaces/pcie.h>
#include <libraries/pcitags.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    BAR_SIZE = 0x1000000,
    GGTT = 0x800000,
    SAVED_INDEX = 0x100,
    APERTURE = 0x40000000,
    STOLEN = 0x60000000,
    BOOT_BYTES = 640 * 480 * 4
};

static struct Library library;
static struct pci_dev device = {.vendor = 0x8086, .device = 0x5917, .devclass = 0x030000};
static struct IntelGraphics card;
static struct ExecBase system_base;
static struct pci_dev host = {.vendor = 0x8086};
static int regions;
static UBYTE* video;
static struct PCIEIFace pci;
static ULONG* registers;
static ULONG ports[2];
static int pci_refs, timer_refs, devices, owners, depth, errors;
static UWORD command;
static struct Interrupt* reset_hook;
static bool reject_hook;
static unsigned hook_attempts, hooks_added, hooks_removed;
static UWORD graphics_command;
static ULONG private_start;
static unsigned writes;
static ULONG context_id;

enum Failure {
    NONE, PCI_INTERFACE, ATTRIBUTES, OCCUPIED, CLOCK_OPEN, CLOCK_INTERFACE
};
static enum Failure failure;

static struct Interface* APICALL obtain(struct ExecIFace* self, struct Library* base, CONST_STRPTR name,
    ULONG version, const struct TagItem* tags)
{
    (void)self;
    if (version != 1 || strcmp(name, "main") || tags) {
        ++errors;
        return NULL;
    }

    if (base == &library) {
        if (failure == PCI_INTERFACE) {
            return NULL;
        }
        ++pci_refs;
        return (struct Interface*)&pci;
    }

    if (failure == CLOCK_INTERFACE) {
        return NULL;
    }
    struct Interface* timer = IExec->GetInterface(base, name, version, tags);
    if (timer) {
        ++timer_refs;
    }
    return timer;
}

static void APICALL drop(struct ExecIFace* self, struct Interface* iface)
{
    (void)self;
    if (iface == (struct Interface*)&pci) {
        if (owners || --pci_refs != 0) {
            ++errors;
        }
    } else {
        IExec->DropInterface(iface);
        --timer_refs;
    }
}

static LONG APICALL openTimer(struct ExecIFace* self, CONST_STRPTR name, ULONG unit,
    struct IORequest* request, ULONG flags)
{
    (void)self;
    if (failure == CLOCK_OPEN) {
        request->io_Device = (APTR)-1;
        return -1;
    }

    LONG result = IExec->OpenDevice(name, unit, request, flags);
    if (!result) {
        ++devices;
    }
    return result;
}

static APTR APICALL closeTimer(struct ExecIFace* self, struct IORequest* request)
{
    (void)self;
    if (timer_refs || --devices != 0) {
        ++errors;
        return NULL;
    }
    return IExec->CloseDevice(request);
}

static void APICALL disable(struct ExecIFace* self)
{
    (void)self;
    ++depth;
}

static void APICALL enable(struct ExecIFace* self)
{
    (void)self;
    if (--depth || ports[0] != SAVED_INDEX) {
        ++errors;
    }
}

static ULONG APICALL attributes(struct PCIEIFace* self, struct pci_dev* dev, struct TagItem* tags)
{
    if (self != &pci || dev != &device || failure == ATTRIBUTES) {
        return 0;
    }

    ULONG count = 0;
    for (; tags->ti_Tag; ++tags) {
        ULONG* out = (ULONG*)tags->ti_Data;
        switch (tags->ti_Tag) {
            case PRM_MemoryAddr0: *out = (ULONG)registers; break;
            case PRM_MemorySize0: *out = BAR_SIZE; break;
            case PRM_MemorySize2: *out = BAR_SIZE; break;
            case PRM_MemoryFlags0: *out = 0; break;
            case PRM_MemoryAddr4: *out = (ULONG)ports; break;
            case PRM_MemorySize4: *out = sizeof(ports); break;
            case PRM_MemoryFlags4: *out = 1; break;
            default: return 0;
        }
        ++count;
    }
    return count;
}

static BOOL APICALL claim(struct PCIEIFace* self, struct pci_dev* dev, struct TagItem* tags)
{
    if (self != &pci || dev != &device || tags->ti_Tag != PRM_BoardOwner || failure == OCCUPIED) {
        return FALSE;
    }

    owners += tags->ti_Data ? 1 : -1;
    return TRUE;
}

static UWORD APICALL readCommand(struct PCIEIFace* self, UBYTE offset, struct pci_dev* dev)
{
    if (self == &pci && dev == &device && offset == 0x50) {
        return 0x100;
    }
    if (self != &pci || dev != &device || offset != 4) {
        ++errors;
    }
    return private_start ? graphics_command : command;
}

static struct pci_dev* APICALL findHost(struct PCIEIFace* self, ULONG type, struct pci_dev* previous)
{
    return self == &pci && type == 0x060000 && !previous ? &host : NULL;
}

static ULONG APICALL readConfig(struct PCIEIFace* self, UBYTE offset, struct pci_dev* dev)
{
    if (self == &pci && dev == &device) {
        switch (offset) {
            case 0x18: return APERTURE;
            case 0x1c: return 0;
            case 0x5c: return STOLEN;
        }
    }
    if (self == &pci && dev == &host && offset == 0x58) {
        return 0;
    }

    ++errors;
    return ~0UL;
}

static APTR APICALL mapRegion(struct PCIEIFace* self, struct pci_dev* dev, ULONG address, ULONG bytes)
{
    if (private_start && regions == 1 && address == APERTURE + private_start && bytes &&
        bytes <= BAR_SIZE - private_start) {
        ++regions;
        return video + private_start;
    }

    if (self != &pci || dev != &device || regions || address != APERTURE + BOOT_BYTES ||
        bytes < BOOT_BYTES || bytes > BAR_SIZE - BOOT_BYTES) {
        ++errors;
        return NULL;
    }

    ++regions;
    return video + BOOT_BYTES;
}

static void APICALL unmapRegion(struct PCIEIFace* self, struct pci_dev* dev, APTR memory)
{
    if (private_start && regions == 2 && memory == video + private_start) {
        --regions;
        return;
    }
    if (self != &pci || dev != &device || memory != video + BOOT_BYTES || --regions) {
        ++errors;
    }
}

static ULONG* decode(APTR address)
{
    if (command == 1 && depth == 1) {
        if (address == ports) {
            return ports;
        }

        ULONG index = ports[0];
        ULONG offset = (index & 1) ? GGTT + (index & ~1UL) : index;
        if (address == ports + 1 && !(offset & 3) && offset < BAR_SIZE) {
            return registers + offset / 4;
        }
    } else if (command == 2 && !depth && (ULONG)address - (ULONG)registers < BAR_SIZE) {
        return address;
    }

    ++errors;
    return ports + 1;
}

static ULONG APICALL readReg(struct PCIEIFace* self, APTR address)
{
    (void)self;
    return *decode(address);
}

// Model acknowledgements and command retirement only. Packet contents are
// checked below, independently of the pixel tests in blitter_copy.c.
static void writeEngine(ULONG reg, ULONG value)
{
    switch (reg) {
        case 0xa278: registers[0x0d84 / 4] = value & 1; break;
        case 0xa270: registers[0x0d88 / 4] = value & 1; break;
        case 0xa188: registers[0x130044 / 4] = value & 1; break;
        case 0x220d0: registers[reg / 4] = value & 1 ? 3 : 0; break;
        case 0x941c:
            registers[0x220d0 / 4] = 0;
            registers[0x223a0 / 4] = 7;
            break;
        case 0x426c: break;
        case 0x2229c: registers[reg / 4] = value & 0x8000; break;
        case 0x223a0:
            registers[reg / 4] = (registers[reg / 4] & 7) | (value & 0x700);
            break;
        case 0x22230:
            if (++writes % 4 == 3) {
                context_id = value;
            }
            if (!(writes % 4)) {
                ULONG* base = (ULONG*)(video + private_start);
                unsigned tail = intelGpuWord(base[1024 + 7]);
                ULONG* ring = base + 3 * 1024 + ((tail + 4096 - 64) & 4095) / 4;
                unsigned slot = (writes / 4 - 1) % 6;
                base[4096] = ring[7];
                base[4097] = ring[8];
                base[1024 + 5] = intelGpuWord(tail);
                registers[0x22370 / 4 + 2 * slot] = 0x18;
                registers[0x22374 / 4 + 2 * slot] = context_id;
                registers[0x223a0 / 4] = (registers[0x223a0 / 4] & 0x700) | slot;
            }
            break;
        default: registers[reg / 4] = value; break;
    }
}

static void APICALL writeReg(struct PCIEIFace* self, ULONG value, APTR address)
{
    (void)self;
    ULONG* target = decode(address);
    if (private_start && address != ports) {
        writeEngine((ULONG)target - (ULONG)registers, value);
    } else {
        *target = value;
    }
}

static BOOL APICALL addReset(struct ExecIFace* self, struct Interrupt* hook)
{
    (void)self;
    ++hook_attempts;
    if (reject_hook || reset_hook) {
        return FALSE;
    }
    // Check that the actual OS4 Exec accepts this callback. Unregister
    // immediately so the guest can never retain a pointer into this test.
    if (!IExec->AddResetCallback(hook)) {
        return FALSE;
    }
    IExec->RemResetCallback(hook);
    ++hooks_added;
    reset_hook = hook;
    return TRUE;
}

static void APICALL removeReset(struct ExecIFace* self, struct Interrupt* hook)
{
    (void)self;
    if (hook != reset_hook) {
        ++errors;
    }
    ++hooks_removed;
    reset_hook = NULL;
}

static BOOL APICALL isNative(struct ExecIFace* self, CONST_APTR code)
{
    (void)self;
    return code != &library;
}

static void APICALL takeLock(struct ExecIFace* self, struct SignalSemaphore* lock)
{
    (void)self;
    IExec->ObtainSemaphore(lock);
}

static void APICALL dropLock(struct ExecIFace* self, struct SignalSemaphore* lock)
{
    (void)self;
    IExec->ReleaseSemaphore(lock);
}

static ULONG APICALL unexpectedFallback(struct ExecIFace* self, CONST_APTR code, const struct TagItem* tags)
{
    (void)self;
    (void)code;
    (void)tags;
    ++errors;
    return 0;
}

static struct ExecIFace exec = {.GetInterface = obtain, .DropInterface = drop, .OpenDevice = openTimer,
    .ObtainSemaphore = takeLock, .ReleaseSemaphore = dropLock, .Emulate = unexpectedFallback,
    .AddResetCallback = addReset, .RemResetCallback = removeReset, .IsNative = isNative,
    .CloseDevice = closeTimer, .Disable = disable, .Enable = enable};

static struct PCIEIFace pci = {.GetBoardAttrsA = attributes, .SetBoardAttrsA = claim,
    .pci_read_config_word = readCommand, .pci_read_config_long = readConfig, .pci_find_class = findHost,
    .ObtainPCIRegion = mapRegion, .ReleasePCIRegion = unmapRegion,
    .pci_inl = readReg, .pci_outl = writeReg};

#define CHECK(test) do { if (!(test)) { printf("Failed at line %d, command %u, failure %d\n", \
    __LINE__, (unsigned)command, failure); return 20; } } while (0)

// Exercise the installed PPC vectors with the real Exec list and copy calls.
// The fixture borrows the open timer and register model for this test only.
static int callbacks(const struct IntelScanout* state, bool indexed)
{
    struct BoardInfo board = {.MemoryBase = state->memory, .MemorySize = state->memory_size, .BoardNum = 2};
    struct IntelBoard display = {.hardware = card, .scanout = *state, .info = &board};
    display.scanout.indexed_supported = indexed;
    display.hardware.exec = (struct ExecBase*)SysBase;
    board.ResolutionsList.mlh_Head = (APTR)&board.ResolutionsList.mlh_Tail;
    board.ResolutionsList.mlh_TailPred = (APTR)&board.ResolutionsList.mlh_Head;
    board.AllocCardMem = &board;
    board.FreeCardMem = &display;

    CHECK(!initIntelBoard(&display, &library, UINT32_MAX));
    CHECK(initIntelBoard(&display, &library, 0x50001000));
    CHECK(!initIntelBoard(&display, &library, 0x50011000));
    display.hardware.exec = card.exec;
    CHECK(board.AllocCardMem == &board && board.FreeCardMem == &display);
    CHECK(board.ResolutionsList.mlh_Head == (APTR)&display.resolution.Node);
    CHECK(!strcmp(display.resolution.Node.ln_Name, "P96-2:" INTEL_BOARD_NAME));
    CHECK(display.resolution.Modes[HI_COLOR] == &display.rgb565 && display.rgb565.Depth == 16);
    CHECK(display.resolution.Modes[TRUE_ALPHA] == &display.xrgb && display.xrgb.Depth == 32);
    CHECK(!!display.resolution.Modes[CHUNKY] == indexed && !!(board.RGBFormats & RGBFF_CLUT) == indexed);
    CHECK(board.CalculateBytesPerRow(&board, 641, RGBFB_B8G8R8A8) == 2624);
    CHECK(board.CalculateBytesPerRow(&board, 640, RGBFB_R5G6B5PC) == 1280);
    CHECK(!board.CalculateBytesPerRow(&board, 16384, RGBFB_B8G8R8A8));
    CHECK(!board.GetCompatibleFormats(&board, RGBFB_NONE));
    CHECK(board.GetPixelClock(&board, &display.xrgb, 0, RGBFB_B8G8R8A8) == state->panel.pixel_clock_hz);

    board.SetGC(&board, &display.xrgb, FALSE);
    CHECK(!board.SetSwitch(&board, TRUE));
    board.SetPanning(&board, board.MemoryBase, 640, 1, 0, RGBFB_B8G8R8A8);
    board.SetPanning(&board, board.MemoryBase + board.MemorySize, 640, 0, 0, RGBFB_B8G8R8A8);
    CHECK(!display.panned && !display.scanout.active);
    board.SetPanning(&board, board.MemoryBase, 640, 0, 0, RGBFB_B8G8R8A8);
    CHECK(display.scanout.active && registers[0x7019c / 4] == BOOT_BYTES);
    CHECK(board.SetDisplay(&board, FALSE) && !(registers[0x70180 / 4] & 0x80000000));
    CHECK(board.SetDisplay(&board, TRUE) && (registers[0x70180 / 4] & 0x80000000));

    board.SetGC(&board, &display.rgb565, FALSE);
    board.SetPanning(&board, board.MemoryBase + 4096, 640, 0, 0, RGBFB_R5G6B5PC);
    CHECK(registers[0x7019c / 4] == BOOT_BYTES + 4096 && (registers[0x70180 / 4] >> 24 & 15) == 14);
    if (indexed) {
        board.SetGC(&board, &display.indexed, FALSE);
        board.SetPanning(&board, board.MemoryBase, 640, 0, 0, RGBFB_CLUT);
        board.CLUT[255].Red = 0x37;
        board.CLUT[255].Blue = 0x16;
        board.SetColorArray(&board, 255, 2);
        CHECK(registers[0x4a000 / 4 + 255] == 0x370016);
    }
    CHECK(board.SetSwitch(&board, FALSE) && !display.scanout.active);
    CHECK(!registers[0x4a000 / 4 + 255] && !registers[0x7019c / 4] && registers[0x70180 / 4] == 0x84000000);
    return 0;
}

static int blitter(const struct IntelScanout* state)
{
    struct IntelBlitter engine = {0};
    struct BoardInfo board = {.ExecBase = &system_base, .MemoryBase = state->memory,
        .MemorySize = state->memory_size, .FillRectDefault = &library, .InvertRectDefault = &library,
        .BlitRectDefault = &library, .BlitRectNoMaskCompleteDefault = &library};

    IExec->InitSemaphore(&board.BoardLock);
    private_start = state->gpu_base + state->memory_size;
    device.owner = &card.owner;
    writes = 0;
    registers[0x22234 / 4] = 1;
    registers[0x223a0 / 4] = 7;

    // BAR access and DMA are independent. Using the index port still
    // requires memory decoding for the graphics aperture.
    hook_attempts = hooks_added = hooks_removed = 0;
    graphics_command = command == 1 ? 5 : 2;
    installIntelBlitter(&engine, &card, state, &board);
    CHECK(!hook_attempts && !board.CardData[1] && regions == 1);
    graphics_command = command | 6;

    reject_hook = true;
    installIntelBlitter(&engine, &card, state, &board);
    CHECK(!reset_hook && !board.CardData[1] && regions == 1 && !engine.queue.pinned);
    CHECK(hook_attempts == 1 && !hooks_added);
    reject_hook = false;

    registers[0x22080 / 4] = 4096;
    installIntelBlitter(&engine, &card, state, &board);
    CHECK(!reset_hook && !board.CardData[1] && regions == 1 && !engine.queue.pinned);
    CHECK(hook_attempts == 2 && hooks_added == 1 && hooks_removed == 1);
    CHECK(!engine.queue.storage.cpu && registers[0x22080 / 4] == 4096);
    registers[0x22080 / 4] = 0;

    installIntelBlitter(&engine, &card, state, &board);
    CHECK(hook_attempts == 3 && hooks_added == 2 && hooks_removed == 1);
    CHECK(reset_hook == &engine.reset && regions == 2 && engine.queue.enabled && engine.queue.pinned);
    CHECK((board.Flags & BIF_BLITTER) && board.CardData[1] == (ULONG)&engine);
    CHECK(board.FillRect && board.InvertRect && board.BlitRect && board.BlitRectNoMaskComplete);

    struct RenderInfo ri = {.Memory = board.MemoryBase, .BytesPerRow = 2560, .RGBFormat = RGBFB_B8G8R8A8};
    struct RenderInfo dst = ri;
    dst.Memory = board.MemoryBase + BOOT_BYTES;
    const volatile uint32_t* packet = engine.batch.cpu;
    board.FillRect(&board, &ri, 2, 1, 4, 3, 0x11223344, 255, ri.RGBFormat);
    CHECK(writes == 4 && intelGpuWord(packet[1]) == 0x03f00a00 && intelGpuWord(packet[6]) == 0x44332211);
    board.InvertRect(&board, &ri, 2, 1, 4, 3, 255, ri.RGBFormat);
    CHECK(writes == 8 && intelGpuWord(packet[1]) == 0x03550a00);
    board.BlitRect(&board, &ri, 0, 0, 10, 5, 4, 3, 255, ri.RGBFormat);
    CHECK(writes == 12 && intelGpuWord(packet[0]) == 0x54f00008);
    board.BlitRectNoMaskComplete(&board, &ri, &dst, 0, 0, 10, 5, 4, 3, 12, ri.RGBFormat);
    CHECK(writes == 16 && !engine.queue.pending && engine.queue.sequence == 4);

    reset_hook->is_Code(NULL, &system_base, reset_hook->is_Data);
    CHECK(!engine.queue.pinned && !engine.queue.enabled && !registers[0x22080 / 4]);
    reset_hook->is_Code(NULL, &system_base, reset_hook->is_Data);
    CHECK(!engine.queue.pinned && !engine.queue.enabled && !errors);
    removeReset(&exec, reset_hook);
    unmapRegion(&pci, &device, video + private_start);
    device.owner = NULL;
    private_start = 0;
    return 0;
}

// One active 640x480 eDP plane and a contiguous 16 MiB stolen-memory window.
static int display(void)
{
    struct IntelScanout state = {0};
    memset(registers, 0, BAR_SIZE);
    registers[0x45404 / 4] = 1UL << 28;
    registers[0x6f400 / 4] = 0x82000000;
    registers[0x7f008 / 4] = 1UL << 30;
    registers[0x6f000 / 4] = (799UL << 16) | 639;
    registers[0x6f008 / 4] = (751UL << 16) | 655;
    registers[0x6f00c / 4] = (524UL << 16) | 479;
    registers[0x6f014 / 4] = (491UL << 16) | 489;
    registers[0x6c05c / 4] = 1;
    registers[0x6c058 / 4] = 1;
    registers[0x6c060 / 4] = 1;
    registers[0x6f040 / 4] = 1;
    registers[0x6f044 / 4] = 21;
    registers[0x70180 / 4] = 0x84000000;
    registers[0x70188 / 4] = 40;
    registers[0x70190 / 4] = (479UL << 16) | 639;
    registers[0x7027c / 4] = 159UL << 16;
    registers[0x1082c0 / 4] = (STOLEN + BAR_SIZE) | 1;
    registers[0xc8250 / 4] = 0xa0000000;
    registers[0xc8254 / 4] = (1500UL << 16) | 180;

    CHECK(intelBacklight(&card, 0) == 12);
    CHECK(intelBacklight(&card, 25) == 25 && registers[0xc8254 / 4] == ((1500UL << 16) | 375));
    CHECK(intelBacklight(&card, 12) == 12 && registers[0xc8250 / 4] == 0xa0000000);

    // Refuse to acquire a framebuffer before any GGTT pages are present.
    CHECK(!acquireIntelScanout(&card, &state) && !regions);
    for (unsigned page = 0; page < BAR_SIZE / 4096; ++page) {
        registers[GGTT / 4 + 2 * page] = (STOLEN + 4096 * page) | 1;
    }

    CHECK(acquireIntelScanout(&card, &state) && regions == 1 && state.gpu_base == BOOT_BYTES);
    CHECK(!blitter(&state));
    CHECK(!callbacks(&state, false) && !callbacks(&state, true));
    CHECK(!programIntelScanout(&card, &state, state.memory_size, 2560, 640, 480, 4, NULL));
    CHECK(!state.active && !registers[0x7019c / 4]);
    CHECK(programIntelScanout(&card, &state, 0, 2560, 640, 480, 4, NULL));
    CHECK(state.active && registers[0x7019c / 4] == BOOT_BYTES);
    blankIntelScanout(&card, &state, TRUE);
    CHECK(!(registers[0x70180 / 4] & 0x80000000));
    blankIntelScanout(&card, &state, FALSE);
    CHECK(registers[0x70180 / 4] & 0x80000000);
    releaseIntelScanout(&card, &state);
    CHECK(!state.active && !state.memory && !regions && !registers[0x7019c / 4]);
    CHECK(registers[0x70180 / 4] == 0x84000000 && registers[0xc8254 / 4] == ((1500UL << 16) | 180));
    return 0;
}

static int run(void)
{
    system_base.MainInterface = (struct Interface*)&exec;
    ports[0] = SAVED_INDEX;
    for (command = 0; command <= 2; ++command) {
        for (failure = NONE; failure <= CLOCK_INTERFACE; ++failure) {
            BOOL opened = openIntelGraphics(&card, &system_base, &library, &device);
            CHECK(!!opened == (command && (failure == NONE || failure >= CLOCK_OPEN)));
            if (opened) {
                CHECK(pci_refs == 1 && owners == 1 && card.pci_iface == &pci);
                CHECK(!openIntelGraphics(&card, &system_base, &library, &device));
                if (failure == NONE) {
                    CHECK(devices == 1 && timer_refs == 1 && card.frequency);
                    ULONG start = intelFenceTime(&card);
                    unsigned polls = 10000;
                    while (polls && intelFenceTime(&card) == start) {
                        --polls;
                    }
                    CHECK(polls);
                    CHECK(!display());
                } else {
                    CHECK(!devices && !timer_refs && !card.frequency && !intelFenceTime(&card));
                }

                ULONG value;
                writeIntelDisplay(&card, 0x70188, 123);
                CHECK(registers[0x70188 / 4] == 123 && readIntelDisplay(&card, 0x70188, &value) && value == 123);
                CHECK(!readIntelDisplay(&card, 3, &value) && !readIntelDisplay(&card, BAR_SIZE, &value));
                ULONG* entry = registers + BAR_SIZE / 4 - 2;
                entry[0] = 0x12345003;
                entry[1] = 0;
                CHECK(readIntelGttPage(&card, 0xfffff, &value) && value == 0x12345000);
                CHECK(!readIntelGttPage(&card, 0x100000, &value));
                entry[1] = 1;
                CHECK(!readIntelGttPage(&card, 0xfffff, &value));
                entry[1] = 0;
                entry[0] = 0;
                CHECK(!readIntelGttPage(&card, 0xfffff, &value));
            }

            closeIntelGraphics(&card);
            closeIntelGraphics(&card);
            CHECK(!errors && !pci_refs && !owners && !timer_refs && !devices && !depth);
            CHECK(!card.timer && !card.pci_iface && !card.device && !card.frequency);
        }
    }

    puts("Intel OS4 blitter ownership, four PPC drawing callbacks, retirement and repeated reset passed");
    puts("PPC RTG mode publication, 8/16/32-bit scanout, panning guards and palette restoration passed");
    puts("Direct and indexed scanout, boot framebuffer restoration and backlight model passed");
    puts("18 OS4 PCI lifecycle cases, real EClock, MMIO and indexed GGTT model passed");
    return 0;
}

int main(void)
{
    registers = malloc(BAR_SIZE);
    if (!registers) {
        return 20;
    }

    video = malloc(BAR_SIZE);
    if (!video) {
        free(registers);
        return 20;
    }

    int result = run();
    free(video);
    free(registers);
    return result;
}
