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
            ULONG control, stride, size, surface;
            ULONG offset = pipe * 0x1000;
            readIntelDisplay(&card, 0x70180 + offset, &control);
            readIntelDisplay(&card, 0x70188 + offset, &stride);
            readIntelDisplay(&card, 0x70190 + offset, &size);
            readIntelDisplay(&card, 0x7019c + offset, &surface);
            printf("Pipe %c primary control %08lx stride %08lx size %08lx surface %08lx\n",
                'A' + pipe, control, stride, size, surface);
        }
        closeIntelGraphics(&card);
    } else {
        puts("Intel display registers unavailable");
    }

    CloseLibrary(PCIEBase);
    return ok ? 0 : 20;
}
