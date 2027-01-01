/* SPDX-License-Identifier: MPL-2.0 */
#include "render_probe.h"
#ifdef __amigaos4__
#include "os4/board.h"
#else
#include <boardinfo.h>
#endif
#include "scanout.h"

static ULONG first_page;
static int bad_page;

BOOL readIntelGttPage(struct IntelGraphics* card, ULONG page, ULONG* physical)
{
    if (!card || page < first_page || page >= first_page + 5) {
        return FALSE;
    }
    *physical = 0x81000000 + (page - first_page) * 4096;
    if ((int)(page - first_page) == bad_page) {
        *physical += 4096;
    }
    return TRUE;
}

BOOL readIntelDisplay(struct IntelGraphics* card, ULONG reg, ULONG* value)
{
    (void)card;
    (void)reg;
    (void)value;
    return FALSE;
}

void writeIntelDisplay(struct IntelGraphics* card, ULONG reg, ULONG value)
{
    (void)card;
    (void)reg;
    (void)value;
}

int testIntelRcsRegion(void)
{
    /* Equality is checked against GGTT and PCI translations, never against
     * the 68k pointer's numerical value. The fixture never dereferences it. */
    struct IntelGraphics card = {0};
    struct IntelScanout scanout = {.memory = (void*)0x18000000, .gpu_base = 0x100000, .memory_size = 0x5000};
    struct IntelRcsRegion region = {0};
    struct IntelRcsProbe probe = {0};
    struct BoardInfo board = {0};
    if (verifyIntelRcsBoard(&probe, &card, &scanout, &board, 10) != INTEL_RCS_PROBE_FAILED ||
        releaseIntelRcsProbe(&probe, &board, 10)) {
        return 0;
    }
    struct IntelRcsRegisters regs;
    struct pci_dev device = {0};

    card.device = &device;
    card.pci = (void*)4;
    card.index_port = (void*)8;
    card.mmio_size = 0x1000000;
    device.owner = NULL;
    if (bindIntelRcsRegisters(&card, &regs)) {
        return 0;
    }
    device.owner = &card.owner;
    if (!bindIntelRcsRegisters(&card, &regs) || regs.owner != &card || !regs.read || !regs.write) {
        return 0;
    }

    first_page = 0x100;
    bad_page = -1;
    if (!locateIntelRcsRegion(&card, &scanout, scanout.memory + 5, 0x3ffb, &region) ||
        region.cpu != (void*)(scanout.memory + 0x1000) || region.ggtt != 0x101000 ||
        region.physical != 0x81001000 || region.bytes != 0x3000) {
        return 0;
    }

    bad_page = 2;
    if (locateIntelRcsRegion(&card, &scanout, scanout.memory + 5, 0x3ffb, &region) ||
        locateIntelRcsRegion(&card, &scanout, scanout.memory + 0x4000, 0x1001, &region) ||
        locateIntelRcsRegion(&card, &scanout, scanout.memory + 3, 0xffd, &region) ||
        locateIntelRcsRegion(&card, &scanout, (void*)0x17ffffff, 0x1000, &region)) {
        return 0;
    }
    return 1;
}
