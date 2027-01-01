/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <exec/memory.h>
#include <interfaces/exec.h>

// CPU-side context and resource records are shared with the retirement task.
static inline APTR allocIntelRenderData(struct ExecIFace* exec, ULONG size)
{
    const struct TagItem tags[] = {
        {AVT_Type, MEMF_SHARED}, {AVT_ClearWithValue, 0}, {TAG_DONE, 0}
    };
    return exec->AllocVecTagList(size, tags);
}
