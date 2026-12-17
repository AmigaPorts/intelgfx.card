/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"

#include <libraries/pcitags.h>
#include <proto/exec.h>
#include <proto/pcie.h>
#include <stdio.h>

struct Library* PCIEBase;

int main(void)
{
    PCIEBase = OpenLibrary("pcie.library", 2);
    if (!PCIEBase) {
        PCIEBase = OpenLibrary("bcmpcie.library", 2);
    }

    if (!PCIEBase) {
        return 20;
    }

    struct IntelGraphics card = {0};
    struct pci_dev* device = pci_find_device(0x8086, 0x5917, NULL);
    BOOL ok = openIntelGraphics(&card, SysBase, PCIEBase, device);
    if (ok) {
        printf("8086:5917 display registers via %s\n", card.mmio ? "memory BAR" : "indexed I/O BAR");
        ULONG aperture = 0, size = 0;
        struct TagItem tags[] = {
            {PRM_MemoryAddr2, (ULONG)&aperture}, {PRM_MemorySize2, (ULONG)&size}, {TAG_DONE, 0}
        };
        if (GetBoardAttrsA(device, tags) == 2) {
            printf("Graphics aperture %08lx:%08lx, guest %08lx, size %08lx\n",
                pci_read_config_long(0x1c, device), pci_read_config_long(0x18, device) & ~15UL, aperture, size);
        }

        for (unsigned pipe = 0; pipe < 3; ++pipe) {
            struct IntelPlane plane;
            if (!readIntelPrimaryPlane(&card, pipe, &plane)) {
                printf("Pipe %c register read failed\n", 'A' + pipe);
                ok = FALSE;
                continue;
            }

            if (plane.enabled) {
                printf("Pipe %c primary %u x %u, control %08lx stride %08lx surface %08lx\n",
                    'A' + pipe, (unsigned)plane.width, (unsigned)plane.height, plane.control, plane.stride, plane.surface);
            } else {
                printf("Pipe %c %s\n", 'A' + pipe, plane.powered ? "primary disabled" : "powered down");
            }
        }
        struct IntelPanelTiming panel;
        if (readIntelPanelTiming(&card, &panel)) {
            printf("eDP pipe %c: horizontal %u %u %u %u (%c), vertical %u %u %u %u (%c)\n",
                'A' + panel.pipe, panel.width, panel.hsync_start, panel.hsync_end, panel.htotal,
                panel.hsync_positive ? '+' : '-', panel.height, panel.vsync_start, panel.vsync_end,
                panel.vtotal, panel.vsync_positive ? '+' : '-');
            if (panel.pixel_clock_hz) {
                printf("eDP stream clock %lu Hz\n", panel.pixel_clock_hz);
            }
        }
        closeIntelGraphics(&card);
    } else {
        puts("Intel display registers unavailable");
    }

    CloseLibrary(PCIEBase);
    return ok ? 0 : 20;
}
