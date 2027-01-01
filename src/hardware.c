/* SPDX-License-Identifier: MPL-2.0 */
#ifdef __amigaos4__
#ifndef __USE_INLINE__
#define __USE_INLINE__
#endif
#ifndef __NOGLOBALIFACE__
#define __NOGLOBALIFACE__
#endif
#define INTEL_EXEC(card) struct ExecIFace* IExec = (struct ExecIFace*)(card)->exec->MainInterface
#define INTEL_TIMER(card) struct TimerIFace* ITimer = (card)->timer
#else
#define INTEL_EXEC(card) struct ExecBase* SysBase = (card)->exec
#define INTEL_TIMER(card) struct Device* TimerBase = (card)->clock.tr_node.io_Device
#endif

#include "hardware.h"

#include <stdint.h>
#include <libraries/pcitags.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/timer.h>
#include <proto/pcie.h>

BOOL openIntelGraphics(struct IntelGraphics* card, struct ExecBase* exec, struct Library* PCIEBase,
    struct pci_dev* device)
{
    if (!card || card->device || !exec || !PCIEBase || !device || device->vendor != 0x8086 ||
        device->device != 0x5917 || device->devclass != 0x030000) {
        return FALSE;
    }

#ifdef __amigaos4__
    // Keep both interfaces for the lifetime of the card. Register and fence
    // operations can run in a different task from the one opening the card.
    struct ExecIFace* IExec = (struct ExecIFace*)exec->MainInterface;
    struct PCIEIFace* IPCIE = (struct PCIEIFace*)GetInterface(PCIEBase, "main", 1, NULL);
    if (!IPCIE) {
        return FALSE;
    }
#endif

    ULONG mmio = 0, mmio_size = 0, mmio_flags = 0;
    ULONG port = 0, port_size = 0, port_flags = 0;
    struct TagItem resources[] = {
        {PRM_MemoryAddr0, (ULONG)&mmio}, {PRM_MemorySize0, (ULONG)&mmio_size},
        {PRM_MemoryFlags0, (ULONG)&mmio_flags}, {PRM_MemoryAddr4, (ULONG)&port},
        {PRM_MemorySize4, (ULONG)&port_size}, {PRM_MemoryFlags4, (ULONG)&port_flags}, {TAG_DONE, 0}
    };
    if (GetBoardAttrsA(device, resources) != 6 || (mmio_flags & 1) || mmio_size < 0x80000) {
#ifdef __amigaos4__
        DropInterface((struct Interface*)IPCIE);
#endif
        return FALSE;
    }

    card->owner.ln_Name = "intelgfx.card";
    struct TagItem owner[] = {{PRM_BoardOwner, (ULONG)&card->owner}, {TAG_DONE, 0}};
    if (!SetBoardAttrsA(device, owner)) {
#ifdef __amigaos4__
        DropInterface((struct Interface*)IPCIE);
#endif
        return FALSE;
    }

#ifdef __amigaos4__
    card->pci_iface = IPCIE;
#endif

    card->exec = exec;
    card->pci = PCIEBase;
    card->device = device;
    card->mmio_size = mmio_size;
    UWORD command = pci_read_config_word(4, device);
    if (mmio && (command & 2)) {
        /* PRM_MemoryAddr0 is the CPU mapping even when BAR0 is above 4 GiB. */
        card->mmio = (UBYTE*)mmio;
    }
    if (!card->mmio && (command & 1) && (port_flags & 1) && port_size >= 8 && port && !(port & 3)) {
        card->index_port = (UBYTE*)port;
    }
    if (!card->mmio && !card->index_port) {
        closeIntelGraphics(card);
        return FALSE;
    }

#ifndef __amigaos4__
    struct ExecBase* SysBase = exec;
#endif
    card->clock.tr_node.io_Message.mn_Length = sizeof(card->clock);
    if (!OpenDevice(TIMERNAME, UNIT_MICROHZ, &card->clock.tr_node, 0)) {
#ifdef __amigaos4__
        card->timer = (struct TimerIFace*)GetInterface((struct Library*)card->clock.tr_node.io_Device,
            "main", 1, NULL);
        if (!card->timer) {
            CloseDevice(&card->clock.tr_node);
            card->clock.tr_node.io_Device = NULL;
            return TRUE;
        }
#endif
        INTEL_TIMER(card);
        struct EClockVal now;
        card->frequency = ReadEClock(&now);
    }
    return TRUE;
}

ULONG intelFenceTime(struct IntelGraphics* card)
{
    if (!card || !card->frequency) {
        return 0;
    }
    INTEL_TIMER(card);
    struct EClockVal now;
    ReadEClock(&now);
    return now.ev_lo;
}

void closeIntelGraphics(struct IntelGraphics* card)
{
    if (card && card->device) {
        INTEL_EXEC(card);
#ifdef __amigaos4__
        if (card->timer) {
            DropInterface((struct Interface*)card->timer);
            card->timer = NULL;
        }
#endif
        if (card->clock.tr_node.io_Device && card->clock.tr_node.io_Device != (APTR)-1) {
            CloseDevice(&card->clock.tr_node);
            card->clock.tr_node.io_Device = NULL;
            card->frequency = 0;
        }
        INTEL_PCI(card);
        struct TagItem owner[] = {{PRM_BoardOwner, 0}, {TAG_DONE, 0}};
        SetBoardAttrsA(card->device, owner);
#ifdef __amigaos4__
        DropInterface((struct Interface*)IPCIE);
        card->pci_iface = NULL;
#endif
        card->device = NULL;
        card->mmio = NULL;
        card->index_port = NULL;
    }
}

BOOL readIntelDisplay(struct IntelGraphics* card, ULONG offset, ULONG* value)
{
    if (!card || !card->device || !value || (offset & 3) || offset >= card->mmio_size) {
        return FALSE;
    }

    INTEL_PCI(card);
    if (card->mmio) {
        *value = pci_inl(card->mmio + offset);
    } else {
        INTEL_EXEC(card);
        Disable();
        ULONG previous = pci_inl(card->index_port);
        pci_outl(offset, card->index_port);
        *value = pci_inl(card->index_port + 4);
        pci_outl(previous, card->index_port);
        Enable();
    }
    return TRUE;
}

void writeIntelDisplay(struct IntelGraphics* card, ULONG offset, ULONG value)
{
    INTEL_PCI(card);
    if (card->mmio) {
        pci_outl(value, card->mmio + offset);
        return;
    }

    INTEL_EXEC(card);
    Disable();
    ULONG previous = pci_inl(card->index_port);
    pci_outl(offset, card->index_port);
    pci_outl(value, card->index_port + 4);
    pci_outl(previous, card->index_port);
    Enable();
}

BOOL readIntelGttPage(struct IntelGraphics* card, ULONG page, ULONG* physical)
{
    INTEL_PCI(card);
    ULONG offset = page * 8;
    ULONG low, high;

    if (!physical || page >= 0x100000 || card->mmio_size < 0x1000000) {
        return FALSE;
    }

    if (card->mmio) {
        low = pci_inl(card->mmio + 0x800000 + offset);
        high = pci_inl(card->mmio + 0x800004 + offset);
    } else {
        INTEL_EXEC(card);
        Disable();
        ULONG previous = pci_inl(card->index_port);
        /* The indexed port selects the GGTT with bit 0. */
        pci_outl(offset | 1, card->index_port);
        low = pci_inl(card->index_port + 4);
        pci_outl((offset + 4) | 1, card->index_port);
        high = pci_inl(card->index_port + 4);
        pci_outl(previous, card->index_port);
        Enable();
    }

    if (!(low & 1) || high) {
        return FALSE;
    }

    *physical = low & ~4095UL;
    return TRUE;
}

BOOL readIntelPrimaryPlane(struct IntelGraphics* card, unsigned pipe, struct IntelPlane* plane)
{
    ULONG power;
    if (!plane || pipe > 2 || !readIntelDisplay(card, 0x45404, &power) || power == ~0UL) {
        return FALSE;
    }

    struct IntelPlane state = {0};
    ULONG well = pipe == 0 ? 1UL << 28 : 1UL << 30;
    state.powered = (power & well) != 0;
    if (state.powered) {
        ULONG base = 0x70180 + pipe * 0x1000;
        if (!readIntelDisplay(card, base, &state.control) || state.control == ~0UL) {
            return FALSE;
        }

        state.enabled = (state.control >> 31) != 0;
        if (state.enabled) {
            ULONG size;
            if (!readIntelDisplay(card, base + 0x08, &state.stride) ||
                !readIntelDisplay(card, base + 0x10, &size) ||
                !readIntelDisplay(card, base + 0x1c, &state.surface)) {
                return FALSE;
            }

            state.width = (size & 0x1fff) + 1;
            state.height = ((size >> 16) & 0xfff) + 1;
        }
    }

    *plane = state;
    return TRUE;
}

static ULONG panelPixelClock(struct IntelGraphics* card)
{
    ULONG clocks, rates, locks, m, n;
    if (!readIntelDisplay(card, 0x6c05c, &clocks) || !(clocks & 1) || (clocks & (1UL << 15)) ||
        !readIntelDisplay(card, 0x6c058, &rates) || !readIntelDisplay(card, 0x6c060, &locks) ||
        !readIntelDisplay(card, 0x6f040, &m) || !readIntelDisplay(card, 0x6f044, &n)) {
        return 0;
    }

    unsigned pll = (clocks >> 1) & 3;
    ULONG config = (rates >> (6 * pll)) & 63;
    if (!(locks & (1UL << (8 * pll))) || !(config & 1) || (config & 32)) {
        return 0;
    }

    /* DPLL_CTRL1 link rates expressed as DP symbols per second (8b/10b).
     * The transcoder transmits the stream clock to link clock ratio as M/N. */
    static const ULONG symbol_hz[] = {540000000, 270000000, 162000000, 324000000, 216000000, 432000000};
    unsigned rate = (config >> 1) & 7;
    m &= 0xffffff;
    n &= 0xffffff;
    if (rate >= sizeof(symbol_hz) / sizeof(symbol_hz[0]) || !m || !n) {
        return 0;
    }

    uint64_t hz = ((uint64_t)symbol_hz[rate] * m + n / 2) / n;
    return hz <= UINT32_MAX ? (ULONG)hz : 0;
}

/* Kaby Lake PRM, Vol. 2c, TRANS_DDI_FUNC_CTL_EDP and TRANS timing registers. */
BOOL readIntelPanelTiming(struct IntelGraphics* card, struct IntelPanelTiming* timing)
{
    ULONG power, control, config, horizontal, vertical, hsync, vsync;
    if (!timing || !readIntelDisplay(card, 0x45404, &power) || power == ~0UL ||
        !(power & (1UL << 28)) || !readIntelDisplay(card, 0x6f400, &control) ||
        !(control & (1UL << 31)) || ((control >> 24) & 7) != 2 ||
        !readIntelDisplay(card, 0x7f008, &config) || !(config & (1UL << 30)) || ((config >> 21) & 3)) {
        return FALSE;
    }

    /* The eDP transcoder can be driven by any of the three pipes. */
    ULONG input = (control >> 12) & 7;
    if (input != 0 && input != 5 && input != 6) {
        return FALSE;
    }

    if (!readIntelDisplay(card, 0x6f000, &horizontal) || !readIntelDisplay(card, 0x6f008, &hsync) ||
        !readIntelDisplay(card, 0x6f00c, &vertical) || !readIntelDisplay(card, 0x6f014, &vsync)) {
        return FALSE;
    }

    struct IntelPanelTiming state = {
        .pixel_clock_hz = panelPixelClock(card),
        .width = (horizontal & 0x1fff) + 1, .height = (vertical & 0xfff) + 1,
        .htotal = ((horizontal >> 16) & 0x1fff) + 1, .vtotal = ((vertical >> 16) & 0x1fff) + 1,
        .hsync_start = (hsync & 0x1fff) + 1, .hsync_end = ((hsync >> 16) & 0x1fff) + 1,
        .vsync_start = (vsync & 0x1fff) + 1, .vsync_end = ((vsync >> 16) & 0x1fff) + 1,
        .pipe = input ? input - 4 : 0,
        .hsync_positive = (control >> 16) & 1, .vsync_positive = (control >> 17) & 1
    };

    if (state.width > state.hsync_start || state.hsync_start >= state.hsync_end ||
        state.hsync_end > state.htotal || state.height > state.vsync_start ||
        state.vsync_start >= state.vsync_end || state.vsync_end > state.vtotal) {
        return FALSE;
    }

    *timing = state;
    return TRUE;
}
