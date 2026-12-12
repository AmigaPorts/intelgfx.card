/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Encode the Kaby Lake format for a pull-constant surface. The caller owns a
 * read-only GPU mapping covering these cache lines and supplies host-endian,
 * padded constant words separately. */
bool encodeIntelConstantSurface(uint64_t address, uint32_t bytes, unsigned mocs, uint32_t words[16]);
