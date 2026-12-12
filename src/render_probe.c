/* SPDX-License-Identifier: MPL-2.0 */
#include "render_probe.h"
#include "render_memory.h"

static struct IntelRcsRegion portion(const struct IntelRcsRegion* all, uint32_t offset, uint32_t bytes)
{
    return (struct IntelRcsRegion){all->cpu + offset / 4, all->ggtt + offset, all->physical + offset, bytes};
}

enum IntelRcsProbeResult verifyIntelRcsCopy(struct IntelRcsProbe* probe,
    const struct IntelRcsRegion* workspace, unsigned polls)
{
    if (!probe || probe->queue.storage.cpu || !workspace || !workspace->cpu ||
        ((uintptr_t)workspace->cpu & 3) || ((workspace->ggtt | workspace->physical) & 4095) ||
        workspace->bytes < INTEL_RCS_PROBE_BYTES ||
        workspace->physical > (UINT64_C(1) << 39) - INTEL_RCS_PROBE_BYTES ||
        workspace->ggtt > (UINT64_C(1) << 32) - INTEL_RCS_PROBE_BYTES ||
        !probe->regs.owner || !probe->regs.read || !probe->regs.write || !polls) {
        return INTEL_RCS_PROBE_FAILED;
    }

    struct IntelRcsRegion tables = portion(workspace, INTEL_RCS_QUEUE_BYTES, 4 * 4096);
    struct IntelRcsRegion batch = portion(workspace, INTEL_RCS_QUEUE_BYTES + 4 * 4096, 4096);
    struct IntelRcsRegion target = portion(workspace, INTEL_RCS_QUEUE_BYTES + 5 * 4096, 4096);

    probe->mappings[0] = (struct IntelRcsMapping){0x10000, batch.physical, 4096, false};
    probe->mappings[1] = (struct IntelRcsMapping){0x11000, target.physical, 4096, true};
    if (!initIntelRcsQueue(&probe->queue, workspace, &tables, probe->mappings, 2, 1, 0)) {
        return INTEL_RCS_PROBE_FAILED;
    }

    /* Intel KBL MI_COPY_MEM_MEM uses a pair of 64-bit addresses. Both use
     * our PPGTT. The destination and source straddle distinct cache lines. */
    batch.cpu[0] = intelGpuWord((46U << 23) | 3);
    batch.cpu[1] = intelGpuWord(0x11000 + 132);
    batch.cpu[2] = 0;
    batch.cpu[3] = intelGpuWord(0x11000 + 28);
    batch.cpu[4] = 0;
    batch.cpu[5] = intelGpuWord(0x05000000);

    for (unsigned i = 0; i < 1024; ++i) {
        target.cpu[i] = intelGpuWord(0xa58c1023U ^ i);
    }

    bool active = openIntelRcsEngine(&probe->engine, &probe->queue, &probe->regs, polls);
    bool passed = active &&
        submitIntelRcsQueue(&probe->queue, &probe->regs, 0, &batch, 0, 24) &&
        pollIntelRcsQueue(&probe->queue, &probe->regs, polls);

    if (passed) {
        for (unsigned i = 0; i < 1024; ++i) {
            uint32_t expected = 0xa58c1023U ^ (i == 33 ? 7 : i);
            if (intelGpuWord(target.cpu[i]) != expected) {
                passed = false;
                break;
            }
        }
    }

    if (!closeIntelRcsEngine(&probe->engine, polls) ||
        !releaseIntelRcsQueue(&probe->queue, &probe->regs, polls)) {
        return INTEL_RCS_PROBE_PINNED;
    }

    return passed ? INTEL_RCS_PROBE_PASSED : INTEL_RCS_PROBE_FAILED;
}
