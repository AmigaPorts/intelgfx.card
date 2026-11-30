/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"

#include <libraries/pcitags.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/pcie.h>

BOOL openIntelGraphics(struct IntelGraphics* card, struct ExecBase* exec, struct Library* PCIEBase,
    struct pci_dev* device)
{
    if (!card || card->device || !exec || !PCIEBase || !device || device->vendor != 0x8086 ||
        device->device != 0x5917 || device->devclass != 0x030000) {
        return FALSE;
    }

    ULONG mmio = 0, mmio_size = 0, mmio_flags = 0;
    ULONG port = 0, port_size = 0, port_flags = 0;
    struct TagItem resources[] = {
        {PRM_MemoryAddr0, (ULONG)&mmio}, {PRM_MemorySize0, (ULONG)&mmio_size},
        {PRM_MemoryFlags0, (ULONG)&mmio_flags}, {PRM_MemoryAddr4, (ULONG)&port},
        {PRM_MemorySize4, (ULONG)&port_size}, {PRM_MemoryFlags4, (ULONG)&port_flags}, {TAG_DONE, 0}
    };
    if (GetBoardAttrsA(device, resources) != 6 || (mmio_flags & 1) || mmio_size < 0x80000) {
        return FALSE;
    }

    card->owner.ln_Name = "intelgfx.card";
    struct TagItem owner[] = {{PRM_BoardOwner, (ULONG)&card->owner}, {TAG_DONE, 0}};
    if (!SetBoardAttrsA(device, owner)) {
        return FALSE;
    }

    card->exec = exec;
    card->pci = PCIEBase;
    card->device = device;
    card->mmio_size = mmio_size;
    UWORD command = pci_read_config_word(4, device);
    if (mmio && (command & 2)) {
        ULONG bus = (ULONG)pci_logic_to_physic_addr((APTR)mmio, device);
        if (bus) {
            card->mmio = ObtainPCIRegion(device, bus, mmio_size);
        }
    }
    if (!card->mmio && (command & 1) && (port_flags & 1) && port_size >= 8 && port && !(port & 3)) {
        card->index_port = (UBYTE*)port;
    }
    if (!card->mmio && !card->index_port) {
        closeIntelGraphics(card);
        return FALSE;
    }
    return TRUE;
}

void closeIntelGraphics(struct IntelGraphics* card)
{
    if (card && card->device) {
        struct Library* PCIEBase = card->pci;
        if (card->mmio) {
            ReleasePCIRegion(card->device, card->mmio);
        }
        struct TagItem owner[] = {{PRM_BoardOwner, 0}, {TAG_DONE, 0}};
        SetBoardAttrsA(card->device, owner);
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

    struct Library* PCIEBase = card->pci;
    if (card->mmio) {
        *value = pci_inl(card->mmio + offset);
    } else {
        struct ExecBase* SysBase = card->exec;
        Disable();
        ULONG previous = pci_inl(card->index_port);
        pci_outl(offset, card->index_port);
        *value = pci_inl(card->index_port + 4);
        pci_outl(previous, card->index_port);
        Enable();
    }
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
