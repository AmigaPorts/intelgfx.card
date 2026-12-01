/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"

#include <dos/var.h>
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/dos.h>
#include <proto/exec.h>

/* Kaby Lake PRM, vol. 12 "DDI AUX Channel" and vol. 2c "TRANS_DDI_FUNC_CTL".
 * The dedicated eDP transcoder connects only to DDI A. */
#define AUX_CTL     0x64010
#define AUX_DATA    0x64014
#define AUX_MUTEX   0x6402c
#define DC_STATE_EN 0x45504
#define BUSY        (1UL << 31)
#define DONE        (1UL << 30)
#define TIMEOUT     (1UL << 28)
#define RX_ERROR    (1UL << 25)
#define MUTEX_ENABLE (1UL << 31)
#define MUTEX_HELD   (1UL << 30)

struct PanelAux {
    struct IntelGraphics* card;
    struct DosLibrary* dos;
    ULONG dc_states, settings;
    BOOL acquired;
};

static BOOL idle(struct PanelAux* aux, ULONG* control)
{
    struct DosLibrary* DOSBase = aux->dos;
    for (unsigned i = 0; i < 65; ++i) {
        if (!readIntelDisplay(aux->card, AUX_CTL, control) || *control == ~0UL) {
            return FALSE;
        }
        if (!(*control & BUSY)) {
            return TRUE;
        }
        if (i == 63) {
            Delay(1); /* Longer than the controller's maximum 1.6 ms timeout. */
        }
    }
    return FALSE;
}

static BOOL acquireAux(struct PanelAux* aux)
{
    struct DosLibrary* DOSBase = aux->dos;
    struct IntelGraphics* card = aux->card;
    ULONG value;
    const ULONG wells = (1UL << 28) | (1UL << 2) | 1; /* PG1, DDI A/E and misc IO */
    if (!readIntelDisplay(card, 0x45404, &value) || value == ~0UL || (value & wells) != wells ||
        !readIntelDisplay(card, 0x6f400, &value) || !(value & BUSY) || ((value >> 24) & 7) != 2 ||
        !readIntelDisplay(card, DC_STATE_EN, &value) || value == ~0UL) {
        return FALSE;
    }

    aux->dc_states = value & 3;
    if (aux->dc_states) {
        writeIntelDisplay(card, DC_STATE_EN, value & ~3UL);
        if (!readIntelDisplay(card, DC_STATE_EN, &value) || (value & 3)) {
            return FALSE;
        }
    }

    if (!readIntelDisplay(card, AUX_MUTEX, &value) || value == ~0UL) {
        return FALSE;
    }
    if (value & MUTEX_ENABLE) {
        /* Reading an enabled mutex that returns status zero takes ownership. */
        for (unsigned attempt = 0; value & MUTEX_HELD; ++attempt) {
            if (attempt == 8) {
                return FALSE;
            }
            Delay(1);
            if (!readIntelDisplay(card, AUX_MUTEX, &value) || !(value & MUTEX_ENABLE)) {
                return FALSE;
            }
        }
        aux->acquired = TRUE;
    } else {
        /* The PRM permits unlocked AUX when PSR1, PSR2 and GTC are inactive.
         * Leave firmware arbitration untouched if another client could use it. */
        ULONG psr1, psr2, gtc;
        if (!readIntelDisplay(card, 0x6f800, &psr1) || !readIntelDisplay(card, 0x6f900, &psr2) ||
            !readIntelDisplay(card, 0x64070, &gtc) || ((psr1 | psr2 | gtc) & (1UL << 31))) {
            return FALSE;
        }
    }
    if (!idle(aux, &value)) {
        return FALSE;
    }
    aux->settings = value & ((1UL << 29) | (3UL << 26) | 0x3ff);
    return TRUE;
}

static void releaseAux(struct PanelAux* aux)
{
    if (aux->acquired) {
        writeIntelDisplay(aux->card, AUX_MUTEX, MUTEX_ENABLE | MUTEX_HELD);
    }
    if (aux->dc_states) {
        ULONG current;
        if (readIntelDisplay(aux->card, DC_STATE_EN, &current) && current != ~0UL) {
            writeIntelDisplay(aux->card, DC_STATE_EN, (current & ~3UL) | aux->dc_states);
        }
    }
}

enum AuxCommand { I2C_WRITE = 0, I2C_READ = 1, I2C_STATUS = 2, MOT = 4 };

enum AuxResult { TRANSFER_ERROR = -1, AUX_DEFER = -2, I2C_DEFER = -3 };

static int decodeReply(struct PanelAux* aux, unsigned received, unsigned type, UBYTE* data, unsigned count)
{
    ULONG word;
    if (!received || received > 17 || !readIntelDisplay(aux->card, AUX_DATA, &word)) {
        return TRANSFER_ERROR;
    }
    switch (word >> 28) {
        case 0: break;
        case 2: return AUX_DEFER;
        case 8: return I2C_DEFER;
        default: return TRANSFER_ERROR;
    }

    if (type != I2C_READ || !count) {
        if (received == 1) {
            return count;
        }
        /* M reports how many bytes the I2C slave accepted. A partial write
         * needs a status query so the EEPROM pointer is not written twice. */
        if (received == 2 && count == 1) {
            unsigned written = (word >> 16) & 255;
            if (written == 1) {
                return 1;
            }
            if (!written) {
                return I2C_DEFER;
            }
        }
        return TRANSFER_ERROR;
    }

    if (received < 2 || received - 1 > count) {
        return TRANSFER_ERROR;
    }
    for (unsigned i = 1; i < received; ++i) {
        if (!(i & 3) && !readIntelDisplay(aux->card, AUX_DATA + (i & ~3U), &word)) {
            return TRANSFER_ERROR;
        }
        data[i - 1] = word >> (24 - 8 * (i & 3));
    }
    return received - 1;
}

/* EDID uses one-byte writes, reads up to 16 bytes, and address-only STOP. */
static int auxTransfer(struct PanelAux* aux, unsigned command, unsigned address, UBYTE* data, unsigned count)
{
    ULONG status, word;
    if (!idle(aux, &status)) {
        return -1;
    }

    unsigned type = command & ~MOT;
    unsigned length = 3;
    word = (ULONG)command << 28 | address << 8;
    if (count && type != I2C_STATUS) {
        word |= count - 1;
        ++length;
    }
    writeIntelDisplay(aux->card, AUX_DATA, word);
    if (count && type == I2C_WRITE) {
        writeIntelDisplay(aux->card, AUX_DATA + 4, (ULONG)data[0] << 24);
        ++length;
    }

    const ULONG flags = DONE | TIMEOUT | RX_ERROR;
    /* 1.6 ms timeout, 8 fast-wake and 32 standard SYNC pulses. */
    writeIntelDisplay(aux->card, AUX_CTL, BUSY | flags | (3UL << 26) | ((ULONG)length << 20) | (7 << 5) | 31);
    if (!idle(aux, &status)) {
        return -1;
    }

    int result = TRANSFER_ERROR;
    if ((status & flags) == DONE) {
        result = decodeReply(aux, (status >> 20) & 31, type, data, count);
    }
    writeIntelDisplay(aux->card, AUX_CTL, aux->settings | flags);
    return result;
}

static int i2cTransfer(struct PanelAux* aux, unsigned command, unsigned address, UBYTE* data, unsigned count)
{
    struct DosLibrary* DOSBase = aux->dos;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        int result = auxTransfer(aux, command, address, data, count);
        if (result >= TRANSFER_ERROR) {
            return result;
        }
        if (result == I2C_DEFER && command == (MOT | I2C_WRITE)) {
            command = MOT | I2C_STATUS;
        }
        Delay(1);
    }
    return -1;
}

static BOOL readBlock(struct PanelAux* aux, unsigned block, UBYTE* data)
{
    UBYTE segment = block >> 1;
    UBYTE offset = block & 1 ? 128 : 0;
    BOOL ok = !segment || i2cTransfer(aux, MOT | I2C_WRITE, 0x30, &segment, 1) == 1;
    if (ok) {
        ok = i2cTransfer(aux, MOT | I2C_WRITE, 0x50, &offset, 1) == 1;
    }

    for (unsigned i = 0; ok && i < 128;) {
        unsigned length = 128 - i < 16 ? 128 - i : 16;
        int got = i2cTransfer(aux, MOT | I2C_READ, 0x50, data + i, length);
        if (got <= 0) {
            ok = FALSE;
        } else {
            i += got;
        }
    }

    if (i2cTransfer(aux, I2C_READ, 0x50, NULL, 0) < 0 || !ok) {
        return FALSE;
    }

    UBYTE sum = 0, bits = 0;
    for (unsigned i = 0; i < 128; ++i) {
        sum += data[i];
        bits |= data[i];
    }
    if (sum || !bits) {
        return FALSE;
    }
    if (block) {
        return TRUE;
    }
    if (data[0] || data[7] || data[18] != 1) {
        return FALSE;
    }
    for (unsigned i = 1; i < 7; ++i) {
        if (data[i] != 255) {
            return FALSE;
        }
    }
    return TRUE;
}

void publishIntelEdid(struct IntelGraphics* card, unsigned unit)
{
    struct ExecBase* SysBase = card->exec;
    struct DosLibrary* DOSBase = (APTR)OpenLibrary("dos.library", 37);
    if (!DOSBase) {
        return;
    }

    char name[] = "P96-" INTEL_BOARD_NAME "-0000.edid";
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 4; ++i) {
        name[sizeof(name) - 7 - i] = hex[(unit >> (4 * i)) & 15];
    }

    struct PanelAux aux = {.card = card, .dos = DOSBase};
    UBYTE first[128];
    UBYTE* data = NULL;
    unsigned blocks = 0;
    BOOL ok = acquireAux(&aux) && readBlock(&aux, 0, first);
    if (ok) {
        blocks = 1 + (unsigned)first[126];
        data = AllocVec(blocks * 128, MEMF_PUBLIC);
        ok = data != NULL;
        if (ok) {
            CopyMem(first, data, 128);
        }
        for (unsigned i = 1; ok && i < blocks; ++i) {
            ok = readBlock(&aux, i, data + 128 * i);
        }
    }
    releaseAux(&aux);

    if (!ok || !SetVar(name, (CONST_STRPTR)data, blocks * 128, GVF_GLOBAL_ONLY | GVF_BINARY_VAR)) {
        DeleteVar(name, GVF_GLOBAL_ONLY);
    }
    if (data) {
        FreeVec(data);
    }
    CloseLibrary((APTR)DOSBase);
}
