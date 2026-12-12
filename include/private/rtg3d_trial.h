/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <rtg3d/driver.h>
#include <exec/semaphores.h>

struct BoardInfo;
struct Library;
struct IntelShaderCacheEntry;

struct IntelShaderCache {
    struct SignalSemaphore lock;
    struct IntelShaderCacheEntry* first;
    ULONG bytes;
};

struct IntelRTGTrialProvider {
    struct RTG3DProvider provider;
    struct Library* card;
    struct BoardInfo* board;
    struct IntelShaderCache shaders;
    BOOL shader_cache_initialized;
};

LONG intelRTGTrialRegistration(struct IntelRTGTrialProvider* trial, struct Library* card,
    struct BoardInfo* board, struct Library* registry, ULONG add);
