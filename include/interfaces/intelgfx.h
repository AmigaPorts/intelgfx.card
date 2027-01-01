/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <exec/interfaces.h>
#include <intelgfx/render.h>

struct BoardInfo;

// Open "main" version 2 for programmable rendering. Version 1 ends at InitCard.
struct IntelGfxIFace {
    struct InterfaceData Data;
    ULONG APICALL (*Obtain)(struct IntelGfxIFace* Self);
    ULONG APICALL (*Release)(struct IntelGfxIFace* Self);
    void APICALL (*Expunge)(struct IntelGfxIFace* Self);
    struct Interface* APICALL (*Clone)(struct IntelGfxIFace* Self);
    BOOL APICALL (*FindCard)(struct IntelGfxIFace* Self, struct BoardInfo* board);
    BOOL APICALL (*InitCard)(struct IntelGfxIFace* Self, struct BoardInfo* board, STRPTR* toolTypes);
    const struct Intel3DInterface* APICALL (*GetIntel3DInterface)(struct IntelGfxIFace* Self, ULONG version);
};
