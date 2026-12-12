/*
 * Copyright © 2013 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */
/* Compiler-only routines from Mesa 74b69717 Intel device and common sources.
 * Copyright 2024 Intel Corporation for the register block routines. */
#include "dev/intel_device_info.h"
#include "dev/intel_debug.h"
#include "util/u_math.h"
#include <strings.h>

enum intel_wa_steppings
intel_device_info_wa_stepping(struct intel_device_info *devinfo)
{
   /* When adding platforms to this function, check to see if
    * stepping-specific workarounds impact the compiler.
    *
    * If a stepping specific compiler workaround is required on a released
    * platform, intel_device_info->revision must be added as a
    * 'compiler_field' in intel_device_info.py
    */

   if (devinfo->platform == INTEL_PLATFORM_PTL) {
      switch (devinfo->revision) {
      case 0:
         return INTEL_STEPPING_A0;
      case 4:
         return INTEL_STEPPING_B0;
      default:
         return INTEL_STEPPING_RELEASE;
      }
   } else if (devinfo->platform == INTEL_PLATFORM_BMG) {
      switch (devinfo->revision) {
      case 0:
         return INTEL_STEPPING_A0;
      case 1:
         return INTEL_STEPPING_A1;
      case 4:
         return INTEL_STEPPING_B0;
      default:
         return INTEL_STEPPING_RELEASE;
      }
   } else if (devinfo->platform == INTEL_PLATFORM_LNL) {
      switch (devinfo->revision) {
      case 0:
         return INTEL_STEPPING_A0;
      case 1:
         return INTEL_STEPPING_A1;
      case 4:
         return INTEL_STEPPING_B0;
      default:
         return INTEL_STEPPING_RELEASE;
      }
   } else if (devinfo->platform == INTEL_PLATFORM_TGL) {
      /* TGL production steppings: B0 and C0 */
      switch (devinfo->revision) {
      case 1:
         return INTEL_STEPPING_B0;
      case 3:
         return INTEL_STEPPING_C0;
      default:
         return INTEL_STEPPING_RELEASE;
      }
   }

   /* all other platforms support only released steppings */
   return INTEL_STEPPING_RELEASE;
}

static unsigned
intel_register_blocks_bits(const struct intel_device_info *devinfo)
{
#define BIT_FOR_NUM_GRF(GRFS) (1u << (((GRFS) / 32) - 1))
   if (INTEL_DEBUG(DEBUG_NO_VRT) || devinfo->ver < 30)
      return BIT_FOR_NUM_GRF(128); /* No VRT, so only 128 grfs */

   const unsigned xe3_bits =
      BIT_FOR_NUM_GRF(32) |
      BIT_FOR_NUM_GRF(64) |
      BIT_FOR_NUM_GRF(96) |
      BIT_FOR_NUM_GRF(128) |
      BIT_FOR_NUM_GRF(160) |
      BIT_FOR_NUM_GRF(192) |
      /* 224 GRFs is not supported */
      BIT_FOR_NUM_GRF(256);

   return xe3_bits;
#undef BIT_FOR_NUM_GRF
}

unsigned
intel_register_blocks(const struct intel_device_info *devinfo,
                      unsigned grf_used)
{
   if (INTEL_DEBUG(DEBUG_NO_VRT))
      return (128 / 32) - 1; /* 3 => 128 regs */

   const unsigned hw_blocks = intel_register_blocks_bits(devinfo);
   const unsigned n_bit = 1u << (DIV_ROUND_UP(grf_used, 32) - 1);
   const unsigned usable = hw_blocks & ~(n_bit - 1);
   return (usable ? ffs(usable) : util_last_bit(hw_blocks)) - 1;
}
