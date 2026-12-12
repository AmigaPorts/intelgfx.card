#include "hardware.h"
#include <libraries/pcitags.h>
#include <proto/exec.h>
#include <proto/pcie.h>
#include <stdio.h>

struct Library* PCIEBase;

int main(int argc, char** argv)
{
    if (argc != 2) return 20;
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
    struct IntelPanelTiming panel;
    struct IntelPlane plane;
    ULONG live, offset, base;
    if (!readIntelPanelTiming(&g, &panel) || !readIntelPrimaryPlane(&g, panel.pipe, &plane) || !plane.enabled) goto finished;
    base = 0x70180 + 0x1000 * panel.pipe;
    if ((plane.control & ((7UL << 10) | 3)) || !readIntelDisplay(&g, base + 0x2c, &live) ||
        !readIntelDisplay(&g, base + 0x24, &offset)) goto finished;
    ULONG fmt = (plane.control >> 24) & 15, bytes = fmt == 4 ? 4 : fmt == 14 ? 2 : 0;
    ULONG pitch = (plane.stride & 1023) * 64;
    ULONG pos = (live & ~4095UL) + (offset >> 16) * pitch + (offset & 0x1fff) * bytes;
    if (!bytes || !aperture || pos >= aperture_size || !pitch ||
        (unsigned long long)pos + (plane.height-1UL)*pitch + plane.width*bytes > aperture_size) goto finished;
    volatile UBYTE* src = (UBYTE*)aperture + pos;
    enum { W = 320, H = 180 };
    static UBYTE samples[H][W][3];
    for (unsigned y=0;y<H;++y) for (unsigned x=0;x<W;++x) {
        volatile UBYTE* px=src+((y*(ULONG)plane.height)/H)*pitch+((x*(ULONG)plane.width)/W)*bytes;
        if (bytes == 4) {
            samples[y][x][0]=px[2]; samples[y][x][1]=px[1]; samples[y][x][2]=px[0];
        } else {
            unsigned v=px[0]+((unsigned)px[1]<<8);
            samples[y][x][0]=((v>>11)*255+15)/31; samples[y][x][1]=(((v>>5)&63)*255+31)/63;
            samples[y][x][2]=((v&31)*255+15)/31;
        }
    }
    printf("Live plane at %08lx format %lu geometry %u x %u pitch %lu\n",pos,fmt,plane.width,plane.height,pitch);
    FILE* out=fopen(argv[1],"wb");
    if (!out) goto finished;
    fprintf(out,"P6\n%d %d\n255\n",W,H);
    size_t n=fwrite(samples,1,sizeof(samples),out);
    if (fclose(out) || n!=sizeof(samples)) goto finished;
    rc = 0;
finished:
    CloseLibrary(PCIEBase);
    return rc;
}
