/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"

#include <stdio.h>
#include <string.h>
#include <dos/var.h>
#include <proto/dos.h>
#include <proto/exec.h>

#define CHECK(condition) do { if (!(condition)) { printf("Failed at line %d\n", __LINE__); return 20; } } while (0)

/* Model the panel's EDID EEPROM and the documented Kaby Lake AUX registers.
 * The library's driver performs all bus operations and real AmigaDOS ENV: I/O. */
static UBYTE panel[384];
static ULONG words[5], status, dc, mutex;
static unsigned segment, cursor, stops, updates;
static ULONG self_refresh;
static BOOL short_reply, defer_write, defer_read, powered, blocked, invalid;

static void reset(void)
{
    status = 0x23f;
    dc = 3;
    mutex = 0;
    segment = cursor = stops = updates = self_refresh = 0;
    short_reply = defer_write = defer_read = blocked = invalid = FALSE;
    powered = TRUE;
}

BOOL readIntelDisplay(struct IntelGraphics* card, ULONG reg, ULONG* value)
{
    (void)card;
    switch (reg) {
        case 0x45404: *value = powered ? 0x10000005 : 0; break;
        case 0x6f400: *value = 0x82000000; break;
        case 0x45504: *value = dc; break;
        case 0x6f800: *value = self_refresh; break;
        case 0x6f900:
        case 0x64070: *value = 0; break;
        case 0x64010: *value = status; break;
        case 0x6402c:
            *value = mutex;
            if (mutex >> 31) {
                mutex |= 1UL << 30;
            }
            break;
        default:
            if (reg < 0x64014 || reg >= 0x64028 || (reg & 3)) {
                invalid = TRUE;
                return FALSE;
            }
            *value = words[(reg - 0x64014) / 4];
    }
    return TRUE;
}

static void exchange(ULONG control)
{
    UBYTE address = words[0] >> 8, command = words[0] >> 28, size = (words[0] & 255) + 1;
    unsigned length = (control >> 20) & 31;
    UBYTE byte = words[1] >> 24;
    memset(words, 0, sizeof(words));

    if (dc || (mutex && mutex != 0xc0000000) || (control & 31) < 25 || (address != 0x50 && address != 0x30)) {
        invalid = TRUE;
    }
    unsigned reply = 0, received = 1;
    if (blocked) {
        reply = 4;
    } else if (command == 4 && length == 5 && size == 1) {
        if (address == 0x30) {
            segment = byte;
        } else {
            cursor = byte;
        }
        if (defer_write) {
            reply = 8;
            defer_write = FALSE;
        }
    } else if (command == 6 && length == 3) {
        ++updates;
        words[0] = 1UL << 16;
        received = 2;
    } else if (command == 5 && address == 0x50 && length == 4 && size <= 16) {
        if (defer_read) {
            defer_read = FALSE;
            reply = 2;
        } else {
            if (short_reply && size > 5) {
                size = 5;
            }
            for (unsigned i = 1; i <= size; ++i) {
                unsigned pos = segment * 256 + cursor++;
                if (pos >= sizeof(panel)) {
                    invalid = TRUE;
                    break;
                }
                words[i / 4] |= (ULONG)panel[pos] << (24 - 8 * (i & 3));
            }
            received += size;
        }
    } else if (command == 1 && address == 0x50 && length == 3) {
        segment = 0;
        ++stops;
    } else {
        invalid = TRUE;
    }
    words[0] |= (ULONG)reply << 28;
    status = (1UL << 30) | ((ULONG)received << 20);
}

void writeIntelDisplay(struct IntelGraphics* card, ULONG reg, ULONG value)
{
    (void)card;
    if (reg == 0x45504) {
        dc = value;
    } else if (reg == 0x6402c) {
        mutex = value & (1UL << 31);
    } else if (reg == 0x64010) {
        if (value >> 31) {
            exchange(value);
        } else {
            status = value & 0x2c0003ff;
        }
    } else if (reg >= 0x64014 && reg < 0x64028 && !(reg & 3)) {
        words[(reg - 0x64014) / 4] = value;
    } else {
        invalid = TRUE;
    }
}

static void checksum(UBYTE* block)
{
    UBYTE sum = 0;
    for (unsigned i = 0; i < 127; ++i) {
        sum += block[i];
    }
    block[127] = -sum;
}

int main(void)
{
    struct IntelGraphics card = {.exec = SysBase};
    const char name[] = "P96-UHD620-000a.edid";
    const LONG flags = GVF_GLOBAL_ONLY | GVF_BINARY_VAR | GVF_DONT_NULL_TERM;
    UBYTE data[sizeof(panel) + 1];

    memset(panel + 1, 255, 6);
    panel[18] = 1;
    panel[126] = 2;
    for (unsigned i = 128; i < sizeof(panel); ++i) {
        panel[i] = i / 2;
    }
    for (unsigned i = 0; i < sizeof(panel); i += 128) {
        checksum(panel + i);
    }

    reset();
    short_reply = defer_write = defer_read = TRUE;
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) == (LONG)sizeof(panel));
    CHECK(!memcmp(data, panel, sizeof(panel)) && stops == 3 && updates == 1);
    CHECK(!invalid && mutex == 0 && dc == 3 && status == 0x23f);

    reset();
    panel[270]++;
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) < 0);
    CHECK(!invalid && stops == 3 && dc == 3 && !mutex);
    panel[270]--;

    reset();
    panel[126] = 0;
    checksum(panel);
    mutex = 1UL << 31;
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) == 128);
    CHECK(!memcmp(data, panel, 128) && stops == 1 && !invalid && mutex == (1UL << 31));

    reset();
    blocked = TRUE;
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) < 0 && !invalid && !mutex && dc == 3);

    reset();
    panel[1] = 0x7f;
    checksum(panel);
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) < 0 && !invalid && stops == 1);

    reset();
    powered = FALSE;
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) < 0 && !invalid && !stops && !mutex && dc == 3);

    reset();
    self_refresh = 1UL << 31;
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) < 0 && !invalid && !stops && !mutex && dc == 3);

    reset();
    mutex = 0xc0000000;
    publishIntelEdid(&card, 10);
    CHECK(GetVar(name, (STRPTR)data, sizeof(data), flags) < 0 && !invalid && !stops && mutex == 0xc0000000 && dc == 3);

    puts("Passed: segmented EDID, short reads, DEFER/status, checksum, header, NACK, power, mutex and stale ENV:");
    return 0;
}
