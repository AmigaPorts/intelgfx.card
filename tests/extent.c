#include "hardware.h"
#include <libraries/pcitags.h>
#include <proto/exec.h>
#include <proto/pcie.h>
#include <stdio.h>

struct Library* PCIEBase;

int main(void)
{
    PCIEBase = OpenLibrary("pcie.library", 2);
    if (!PCIEBase) return 20;
    int rc = 20;
    struct pci_dev* d = pci_find_device(0x8086, 0x5917, NULL);
    if (!d) goto finished;
    ULONG bar = 0, size = 0, flags = 0, port = 0, psize = 0, pflags = 0;
    ULONG aperture = 0, aperture_size = 0;
    struct TagItem tags[] = {
        {PRM_MemoryAddr0, (ULONG)&bar}, {PRM_MemoryFlags0, (ULONG)&flags}, {PRM_MemorySize0, (ULONG)&size},
        {PRM_MemoryAddr4, (ULONG)&port}, {PRM_MemorySize4, (ULONG)&psize}, {PRM_MemoryFlags4, (ULONG)&pflags},
        {PRM_MemoryAddr2, (ULONG)&aperture}, {PRM_MemorySize2, (ULONG)&aperture_size}, {TAG_DONE, 0}
    };
    if (GetBoardAttrsA(d,tags)!=8) goto finished;
    unsigned command = pci_read_config_word(4,d);
    printf("Intel %04x:%04x rev %02x PCI cmd %04x bus master %u\n", d->vendor,d->device,pci_read_config_byte(8,d),command,!!(command & 4));
    printf("BAR0 %08lx:%08lx guest %08lx size %08lx; BAR2 %08lx:%08lx guest %08lx size %08lx\n",
        pci_read_config_long(0x14,d),pci_read_config_long(0x10,d)&~15UL,bar,size,
        pci_read_config_long(0x1c,d),pci_read_config_long(0x18,d)&~15UL,aperture,aperture_size);
    printf("PCI GGC %04x BSM %08lx\n",pci_read_config_word(0x50,d),pci_read_config_long(0x5c,d));
    struct IntelGraphics g = {.exec=SysBase,.pci=PCIEBase,.device=d,.mmio_size=size};
    if ((command & 2) && bar && !(flags & 1)) g.mmio = (UBYTE*)bar;
    else if ((command & 1) && (pflags & 1) && port && psize>=8) g.index_port = (UBYTE*)port;
    else goto finished;
    ULONG reserved, high, phys = 0;
    ULONG stolen = pci_read_config_long(0x5c,d) & 0xfff00000UL;
    if (!readIntelDisplay(&g,0x1082c0,&reserved) || !readIntelDisplay(&g,0x1082c4,&high) || high || !(reserved & 1)) goto finished;
    ULONG end = reserved & 0xfff00000UL;
    if (end <= stolen || end - stolen > ((ULONG)(pci_read_config_word(0x50,d) >> 8) << 25)) goto finished;
    ULONG length = end - stolen;
    if (aperture_size < length) length = aperture_size;
    ULONG off = 0;
    for (; off < length; off += 4096) {
        if (!readIntelGttPage(&g,off >> 12,&phys) || phys != stolen + off) break;
    }
    printf("Stolen %08lx reserved register %08lx protected physical boundary %08lx. Contiguous 4KiB pages %lu, valid [%08lx,%08lx), mapping limit %08lx.\n",stolen,reserved,end,off/4096,0UL,off,length);
    for (unsigned i=0; i<3; ++i) {
        struct IntelPlane plane;
        if (readIntelPrimaryPlane(&g,i,&plane) && plane.enabled) {
            printf("Active pipe %u ctl %08lx surface %08lx size %u x %u pitch %lu\n",i,plane.control,plane.surface,plane.width,plane.height,(plane.stride&1023)*64UL);
        }
    }
    rc = 0;
finished:
    CloseLibrary(PCIEBase);
    return rc;
}
