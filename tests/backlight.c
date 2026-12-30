/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"
#include <stdio.h>

static BOOL active;
static ULONG control, data, reads, writes, change;
static BOOL ignored;

BOOL readIntelPanelTiming(struct IntelGraphics* card, struct IntelPanelTiming* timing)
{
    return card && timing && active;
}

BOOL readIntelDisplay(struct IntelGraphics* card, ULONG offset, ULONG* value)
{
    if (!card || (offset != 0xc8250 && offset != 0xc8254)) {
        return FALSE;
    }

    *value = offset == 0xc8250 ? control : data;
    if (++reads == change) {
        *value ^= 1;
    }
    return TRUE;
}

void writeIntelDisplay(struct IntelGraphics* card, ULONG offset, ULONG value)
{
    ++writes;
    if (!card || offset != 0xc8254 || (value >> 16) != (data >> 16)) {
        puts("Unexpected backlight register write");
        writes += 1000;
    } else if (!ignored) {
        data = value;
    }
}

#define CHECK(test) do { if (!(test)) { printf("Failed at line %d\n", __LINE__); return 20; } } while (0)

int main(void)
{
    struct IntelGraphics card = {0};
    control = 0x80000000;
    data = 0x05dc05dc;
    CHECK(intelBacklight(&card, 12) == -1 && !reads && !writes);

    active = TRUE;
    CHECK(intelBacklight(&card, -1) == -1 && intelBacklight(&card, 101) == -1 && !reads);
    CHECK(intelBacklight(&card, 0) == 100 && !writes);
    CHECK(intelBacklight(&card, 12) == 12 && data == 0x05dc00b4 && writes == 1);
    CHECK(intelBacklight(&card, 12) == 12 && writes == 1);
    CHECK(intelBacklight(&card, 0) == 12 && writes == 1);

    writes = 0;
    control = 0;
    CHECK(intelBacklight(&card, 100) == -1);
    control = ~0UL;
    CHECK(intelBacklight(&card, 100) == -1);
    control = 0xa0000000;
    data = ~0UL;
    CHECK(intelBacklight(&card, 100) == -1);
    data = 0x00100011;
    CHECK(intelBacklight(&card, 100) == -1);
    data = 0x00100000;
    CHECK(intelBacklight(&card, 100) == -1);
    data = 0;
    CHECK(intelBacklight(&card, 100) == -1 && !writes);

    data = 0x05dc00b4;
    change = reads + 3;
    CHECK(intelBacklight(&card, 20) == -1 && !writes);
    change = reads + 4;
    CHECK(intelBacklight(&card, 20) == -1 && !writes);
    ignored = TRUE;
    CHECK(intelBacklight(&card, 20) == -1 && writes == 1);
    ignored = FALSE;

    for (LONG level = 1; level <= 100; ++level) {
        CHECK(intelBacklight(&card, level) == level);
        CHECK((data & 0xffff) == 15UL * level && control == 0xa0000000);
    }
    CHECK(writes == 101);
    data = 0x00080008;
    CHECK(intelBacklight(&card, 1) == 13 && data == 0x00080001);
    puts("Intel panel duty, query, inactive and changing state checks passed");
    return 0;
}
