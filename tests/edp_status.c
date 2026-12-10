/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"
#include <proto/exec.h>
#include <proto/pcie.h>
#include <stdio.h>
struct Library* PCIEBase;

int main(void)
{
    PCIEBase = OpenLibrary("pcie.library", 2);
    if (!PCIEBase) return 20;
    struct IntelGraphics card = {0};
    struct pci_dev* device = pci_find_device(0x8086, 0x5917, NULL);
    if (!openIntelGraphics(&card, SysBase, PCIEBase, device)) {
        puts("Intel board unavailable to status reader");
        CloseLibrary(PCIEBase);
        return 5;
    }
    ULONG power = 0, control = 0, config = 0;
    BOOL ok = readIntelDisplay(&card, 0x45404, &power) && power != ~0UL;
    if (ok) {
        printf("POWER_WELL_CTL2 %08lx; PG1 %u PG2 %u.\n", power,
            (unsigned)((power >> 28) & 1), (unsigned)((power >> 30) & 1));
        if (power & (1UL << 28)) {
            ok = readIntelDisplay(&card, 0x6f400, &control) && control != ~0UL &&
                readIntelDisplay(&card, 0x7f008, &config) && config != ~0UL;
            if (ok) {
                printf("TRANS_DDI_FUNC_CTL_EDP %08lx; enabled %u mode %u.\n", control,
                    (unsigned)(control >> 31), (unsigned)((control >> 24) & 7));
                printf("PIPECONF_EDP %08lx; active %u.\n", config, (unsigned)((config >> 30) & 1));
            }
        }
        for (unsigned pipe = 0; pipe < 3; ++pipe) {
            struct IntelPlane plane;
            if (!readIntelPrimaryPlane(&card, pipe, &plane)) {
                ok = FALSE;
                break;
            }
            printf("Plane %c power %u enabled %u control %08lx.\n", 'A'+pipe,
                (unsigned)!!plane.powered, (unsigned)!!plane.enabled, plane.control);
        }
    }
    closeIntelGraphics(&card);
    CloseLibrary(PCIEBase);
    return ok ? 0 : 20;
}
