/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <exec/execbase.h>
#include <libraries/openpci.h>

struct IntelGraphics {
    struct ExecBase* exec;
    struct Library* pci;
    struct pci_dev* device;
    struct Node owner;
    UBYTE* mmio;
    UBYTE* index_port;
    ULONG mmio_size;
};

BOOL openIntelGraphics(struct IntelGraphics* card, struct ExecBase* exec, struct Library* pci, struct pci_dev* device);
void closeIntelGraphics(struct IntelGraphics* card);
BOOL readIntelDisplay(struct IntelGraphics* card, ULONG offset, ULONG* value);
