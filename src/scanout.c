/* SPDX-License-Identifier: MPL-2.0 */
#include "scanout.h"

#include <stdint.h>
#include <libraries/pcitags.h>
#include "blitter_copy.h"
#include "render_queue.h"
#define __NOLIBBASE__
#include <proto/pcie.h>

#define ENABLE (1UL << 31)
#define PAGE_SIZE 4096UL

/* Kaby Lake PRM, vol. 2c and vol. 12. Plane and pipe registers advance
 * by 0x1000 per pipe; each panel scaler advances by 0x100. */
static ULONG planeBase(const struct IntelScanout* state)
{
    return 0x70180 + state->panel.pipe * 0x1000;
}

static ULONG scalerBase(const struct IntelScanout* state)
{
    return 0x68180 + state->panel.pipe * 0x800;
}

static BOOL snapshot(struct IntelGraphics* card, struct IntelScanout* state)
{
    ULONG value;
    if (!readIntelPanelTiming(card, &state->panel) || !state->panel.pixel_clock_hz ||
        !readIntelPrimaryPlane(card, state->panel.pipe, &state->boot) || !state->boot.enabled ||
        (state->boot.control & ((7UL << 10) | 3)) ||
        !readIntelDisplay(card, 0x43208, &value) || (value & ENABLE)) {
        return FALSE;
    }

    /* Switching the one primary plane must not take another display or a
     * firmware cursor out from under its owner. */
    for (unsigned pipe = 0; pipe < 3; ++pipe) {
        struct IntelPlane plane;
        if (!readIntelPrimaryPlane(card, pipe, &plane)) {
            return FALSE;
        }
        if (!plane.powered) {
            continue;
        }
        if ((plane.enabled && pipe != state->panel.pipe) ||
            !readIntelDisplay(card, 0x70280 + pipe * 0x1000, &value) || (value & ENABLE) ||
            !readIntelDisplay(card, 0x70380 + pipe * 0x1000, &value) || (value & ENABLE) ||
            !readIntelDisplay(card, 0x70080 + pipe * 0x1000, &value) || (value & 0x27)) {
            return FALSE;
        }
    }

    ULONG plane = planeBase(state);
    ULONG pipe = state->panel.pipe * 0x1000;
    ULONG allocation;
    if (!readIntelDisplay(card, 0x6001c + pipe, &state->pipe_size) ||
        !readIntelDisplay(card, plane + 0x0c, &state->plane_position) ||
        !readIntelDisplay(card, plane + 0x24, &state->plane_offset) ||
        !readIntelDisplay(card, 0x7027c + pipe, &allocation) ||
        !readIntelDisplay(card, 0x70268 + pipe, &state->transition)) {
        return FALSE;
    }

    ULONG first = allocation & 1023, last = (allocation >> 16) & 1023;
    if (last < first || last - first + 1 < 160) {
        return FALSE;
    }
    for (unsigned i = 0; i < 8; ++i) {
        if (!readIntelDisplay(card, 0x70240 + pipe + i * 4, &state->watermark[i])) {
            return FALSE;
        }
    }
    for (unsigned i = 0; i < (state->panel.pipe == 2 ? 1U : 2U); ++i) {
        ULONG reg = scalerBase(state) + i * 0x100;
        if (!readIntelDisplay(card, reg, &state->scaler_control[i]) ||
            !readIntelDisplay(card, reg - 12, &state->scaler_size[i])) {
            return FALSE;
        }
    }
    /* Changing the legacy palette is sufficient only in 8-bit gamma mode.
     * Leave a firmware-calibrated precision palette in its original mode. */
    state->indexed_supported = readIntelDisplay(card, 0x4a480 + state->panel.pipe * 0x800, &value) && !(value & 3);
    return TRUE;
}

BOOL acquireIntelScanout(struct IntelGraphics* card, struct IntelScanout* state)
{
    if (!snapshot(card, state)) {
        return FALSE;
    }

    struct Library* PCIEBase = card->pci;
    struct pci_dev* device = card->device;
    ULONG aperture = pci_read_config_long(0x18, device) & ~15UL;
    ULONG stolen = pci_read_config_long(0x5c, device) & 0xfff00000UL;
    unsigned gms = pci_read_config_word(0x50, device) >> 8;
    ULONG reserved, high;
    if (!aperture || pci_read_config_long(0x1c, device) || !stolen || !gms || gms > 0x40 ||
        !readIntelDisplay(card, 0x1082c0, &reserved) ||
        !readIntelDisplay(card, 0x1082c4, &high) || high || !(reserved & 1)) {
        return FALSE;
    }

    /* BIOS-owned boot scanout stays available to native screens. Only use
     * preallocated graphics data below the protected stolen-memory region. */
    uint64_t limit = (uint64_t)gms << 25;
    ULONG protected_base = reserved & 0xfff00000UL;
    if (protected_base <= stolen || protected_base - stolen > limit ||
        state->plane_offset) {
        return FALSE;
    }
    ULONG data_size = protected_base - stolen;
    ULONG boot_pitch = (state->boot.stride & 1023) * 64;
    uint64_t start = (state->boot.surface & ~4095UL) + (uint64_t)boot_pitch * state->boot.height;
    start = (start + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if (!boot_pitch || start >= data_size) {
        return FALSE;
    }

    ULONG aperture_bytes = 0;
    struct TagItem tags[] = {
        {PRM_MemorySize2, (ULONG)&aperture_bytes}, {TAG_DONE, 0}
    };
    if (GetBoardAttrsA(device, tags) != 1 || !aperture_bytes) {
        return FALSE;
    }

    /* The host bridge also describes the protected audio/video memory at the
     * upper end of stolen RAM. Both hardware limits apply. */
    struct pci_dev* host = pci_find_class(0x060000, NULL);
    if (!host || host->vendor != 0x8086 || host->bus != device->bus) {
        return FALSE;
    }
    ULONG pavpc = pci_read_config_long(0x58, host);
    if (pavpc == ~0UL) {
        return FALSE;
    }
    if (pavpc & 1) {
        ULONG base = pavpc & 0xfff00000UL;
        if (base <= stolen) {
            return FALSE;
        }
        if (base - stolen < data_size) {
            data_size = base - stolen;
        }
    }
    if (data_size > aperture_bytes) {
        data_size = aperture_bytes;
    }
    if ((uint64_t)aperture + data_size > UINT64_C(0x100000000)) {
        data_size = 0UL - aperture;
    }

    ULONG first = (state->boot.surface & ~4095UL) / PAGE_SIZE;
    ULONG i = first;
    for (; i < data_size / PAGE_SIZE; ++i) {
        ULONG physical;
        if (!readIntelGttPage(card, i, &physical) ||
            physical != stolen + i * PAGE_SIZE) {
            break;
        }
    }
    data_size = i * PAGE_SIZE;
    if (data_size <= start) {
        return FALSE;
    }
    ULONG available = data_size - (ULONG)start;
    ULONG pitch = (state->panel.width * 4UL + 63) & ~63UL;
    ULONG frame = (pitch * state->panel.height + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    /* Budget the blit engine's command queue, batch, page tables and one
     * frame of scratch outside P96's allocation. Use the complete verified
     * extent when estimating page tables, covering all advertised bytes. */
    const struct IntelRcsMapping mappings[] = {
        {0x10000, 0, PAGE_SIZE, false}, {0x200000, 0, frame, true},
        {UINT64_C(1) << 32, 0, available, true}
    };
    ULONG tables = sizeIntelRcsTables(mappings, 3);
    ULONG private_bytes = INTEL_BCS_QUEUE_BYTES + tables + PAGE_SIZE + frame;
    ULONG wanted = available;
    if (tables && private_bytes <= available && available - private_bytes >= frame) {
        wanted -= private_bytes;
    }
    if (wanted < frame) {
        return FALSE;
    }

    state->aperture = aperture;
    state->stolen = stolen;
    state->data_size = data_size;
    state->gpu_base = (ULONG)start;
    state->memory_size = (ULONG)wanted;
    state->memory = ObtainPCIRegion(device, aperture + state->gpu_base, state->memory_size);
    return state->memory != NULL;
}

void releaseIntelScanout(struct IntelGraphics* card, struct IntelScanout* state)
{
    if (state->memory) {
        restoreIntelScanout(card, state);
        struct Library* PCIEBase = card->pci;
        ReleasePCIRegion(card->device, state->memory);
        state->memory = NULL;
    }
}

static void setWatermarks(struct IntelGraphics* card, const struct IntelScanout* state, BOOL original)
{
    ULONG base = 0x70240 + state->panel.pipe * 0x1000;
    /* Vol. 12: single linear RGB plane with at least 160 DBUF blocks. */
    for (unsigned i = 0; i < 8; ++i) {
        ULONG value = original ? state->watermark[i] : i == 0 ? 0x800080a0 : 0;
        writeIntelDisplay(card, base + i * 4, value);
    }
    writeIntelDisplay(card, base + 0x28, original ? state->transition : 0);
}

static void setScalers(struct IntelGraphics* card, const struct IntelScanout* state, BOOL original)
{
    for (unsigned i = 0; i < (state->panel.pipe == 2 ? 1U : 2U); ++i) {
        if (state->scaler_control[i] & ENABLE) {
            ULONG reg = scalerBase(state) + i * 0x100;
            writeIntelDisplay(card, reg, original ? state->scaler_control[i] : 0);
            writeIntelDisplay(card, reg - 12, original ? state->scaler_size[i] : 0);
        }
    }
}

static ULONG paletteBase(const struct IntelScanout* state)
{
    return 0x4a000 + state->panel.pipe * 0x800;
}

void setIntelPalette(struct IntelGraphics* card, const struct IntelScanout* state,
    UWORD first, UWORD count, const UBYTE* palette)
{
    if (!state->indexed_active || first >= 256 || !palette) {
        return;
    }

    ULONG base = paletteBase(state);
    for (unsigned i = first; i < (unsigned)first + count && i < 256; ++i) {
        const UBYTE* color = palette + 3 * i;
        ULONG entry = (ULONG)color[0] << 16 | (ULONG)color[1] << 8 | color[2];
        writeIntelDisplay(card, base + i * 4, entry);
    }
}

static void restorePalette(struct IntelGraphics* card, struct IntelScanout* state)
{
    if (state->indexed_active) {
        ULONG base = paletteBase(state);
        for (unsigned i = 0; i < 256; ++i) {
            writeIntelDisplay(card, base + i * 4, state->saved_palette[i]);
        }
        state->indexed_active = FALSE;
    }
}

BOOL programIntelScanout(struct IntelGraphics* card, struct IntelScanout* state, ULONG offset,
    UWORD pitch, UWORD width, UWORD height, UWORD bytes, const UBYTE* palette)
{
    if (!state->memory || !pitch || (pitch & 63) || (bytes != 1 && bytes != 2 && bytes != 4) ||
        (bytes == 1 && (!state->indexed_supported || !palette)) ||
        (offset % bytes) || width != state->panel.width || height != state->panel.height ||
        (ULONG)width * bytes > pitch ||
        (uint64_t)offset + (uint64_t)(height - 1) * pitch + (ULONG)width * bytes > state->memory_size) {
        return FALSE;
    }

    ULONG address = state->gpu_base + offset;
    ULONG plane = planeBase(state);
    ULONG within_page = address & (PAGE_SIZE - 1);
    ULONG control = (state->boot.control & ~((15UL << 24) | (1UL << 20))) |
        ((bytes == 1 ? 12UL : bytes == 2 ? 14UL : 4UL) << 24) | ENABLE;

    if (bytes == 1) {
        /* Indexed pixels pass through the pipe's 256-entry RGB lookup table. */
        control = (control & ~((3UL << 21) | (1UL << 23))) | (1UL << 30);
        if (!state->indexed_active) {
            ULONG base = paletteBase(state);
            for (unsigned i = 0; i < 256; ++i) {
                if (!readIntelDisplay(card, base + i * 4, &state->saved_palette[i])) {
                    return FALSE;
                }
            }
            state->indexed_active = TRUE;
            setIntelPalette(card, state, 0, 256, palette);
        }
    } else {
        restorePalette(card, state);
    }

    if (!state->active) {
        setWatermarks(card, state, FALSE);
        setScalers(card, state, FALSE);
        writeIntelDisplay(card, 0x6001c + state->panel.pipe * 0x1000,
            ((ULONG)(width - 1) << 16) | (height - 1));
    }
    writeIntelDisplay(card, plane, control);
    writeIntelDisplay(card, plane + 0x08, pitch / 64);
    writeIntelDisplay(card, plane + 0x0c, 0);
    writeIntelDisplay(card, plane + 0x10, ((ULONG)(height - 1) << 16) | (width - 1));
    writeIntelDisplay(card, plane + 0x24, ((within_page / pitch) << 16) | ((within_page % pitch) / bytes));
    writeIntelDisplay(card, plane + 0x1c, address & ~(PAGE_SIZE - 1));
    state->active = TRUE;
    return TRUE;
}

void restoreIntelScanout(struct IntelGraphics* card, struct IntelScanout* state)
{
    if (!state->active) {
        return;
    }
    ULONG plane = planeBase(state);
    restorePalette(card, state);
    setScalers(card, state, TRUE);
    setWatermarks(card, state, TRUE);
    writeIntelDisplay(card, 0x6001c + state->panel.pipe * 0x1000, state->pipe_size);
    writeIntelDisplay(card, plane, state->boot.control);
    writeIntelDisplay(card, plane + 0x08, state->boot.stride);
    writeIntelDisplay(card, plane + 0x0c, state->plane_position);
    writeIntelDisplay(card, plane + 0x10, ((ULONG)(state->boot.height - 1) << 16) | (state->boot.width - 1));
    writeIntelDisplay(card, plane + 0x24, state->plane_offset);
    writeIntelDisplay(card, plane + 0x1c, state->boot.surface);
    state->active = FALSE;
}

void blankIntelScanout(struct IntelGraphics* card, const struct IntelScanout* state, BOOL blank)
{
    ULONG plane = planeBase(state), control, surface;
    if (state->active && readIntelDisplay(card, plane, &control) && readIntelDisplay(card, plane + 0x1c, &surface)) {
        writeIntelDisplay(card, plane, blank ? control & ~ENABLE : control | ENABLE);
        writeIntelDisplay(card, plane + 0x1c, surface);
    }
}

BOOL intelVerticalBlank(struct IntelGraphics* card, const struct IntelPanelTiming* panel)
{
    ULONG line;
    return readIntelDisplay(card, 0x70000 + panel->pipe * 0x1000, &line) &&
        (line & 0x1fff) >= panel->height;
}
