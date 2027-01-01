/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_power.h"
#include <exec/execbase.h>
#include <devices/timer.h>
#include <libraries/openpci.h>

#define INTEL_BOARD_NAME "UHD620"

// Bind PCI calls to the current card in both hardware and scanout operations.
#ifdef __amigaos4__
#define INTEL_PCI(card) struct PCIEIFace* IPCIE = (card)->pci_iface
#else
#define INTEL_PCI(card) struct Library* PCIEBase = (card)->pci
#endif

struct IntelGraphics {
    struct IntelGraphicsPower power;
    struct ExecBase* exec;
    struct Library* pci;
    struct pci_dev* device;
    struct Node owner;
    UBYTE* mmio;
    UBYTE* index_port;
    ULONG mmio_size;
    struct timerequest clock;
    ULONG frequency;
#ifdef __amigaos4__
    struct PCIEIFace* pci_iface;
    struct TimerIFace* timer;
#endif
};

BOOL openIntelGraphics(struct IntelGraphics* card, struct ExecBase* exec, struct Library* pci, struct pci_dev* device);
ULONG intelFenceTime(struct IntelGraphics* card);
void closeIntelGraphics(struct IntelGraphics* card);
BOOL readIntelDisplay(struct IntelGraphics* card, ULONG offset, ULONG* value);

void writeIntelDisplay(struct IntelGraphics* card, ULONG offset, ULONG value);
void publishIntelEdid(struct IntelGraphics* card, unsigned unit);
BOOL readIntelGttPage(struct IntelGraphics* card, ULONG page, ULONG* physical);

struct IntelPlane {
    BOOL powered, enabled;
    UWORD width, height;
    ULONG control, stride, surface;
};

BOOL readIntelPrimaryPlane(struct IntelGraphics* card, unsigned pipe, struct IntelPlane* plane);

struct IntelPanelTiming {
    ULONG pixel_clock_hz;
    UWORD width, height;
    UWORD htotal, vtotal;
    UWORD hsync_start, hsync_end;
    UWORD vsync_start, vsync_end;
    UBYTE pipe;
    BOOL hsync_positive, vsync_positive;
};

BOOL readIntelPanelTiming(struct IntelGraphics* card, struct IntelPanelTiming* timing);
LONG intelBacklight(struct IntelGraphics* card, LONG percent);
