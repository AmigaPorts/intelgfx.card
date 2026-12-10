/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdint.h>

static inline uint32_t intelGpuWord(uint32_t value)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(value);
#elif __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return value;
#else
#error Unknown host byte order
#endif
}
