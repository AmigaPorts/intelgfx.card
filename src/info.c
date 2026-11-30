/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"

#include <proto/exec.h>
#include <proto/pcie.h>
#include <stdio.h>

struct Library* PCIEBase;

int main(void)
{
    PCIEBase = OpenLibrary("pcie.library", 2);
    if (!PCIEBase) {
        return 20;
    }

    struct IntelGraphics card = {0};
    struct pci_dev* device = pci_find_device(0x8086, 0x5917, NULL);
    BOOL ok = openIntelGraphics(&card, SysBase, PCIEBase, device);
    if (ok) {
        printf("8086:5917 display registers via %s\n", card.mmio ? "memory BAR" : "indexed I/O BAR");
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
        closeIntelGraphics(&card);
    } else {
        puts("Intel display registers unavailable");
    }

    CloseLibrary(PCIEBase);
    return ok ? 0 : 20;
}
