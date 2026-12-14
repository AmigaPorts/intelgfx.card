/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "render_power.h"
#include <stdbool.h>
#include <stdint.h>

struct IntelGraphics;
struct IntelScanout;

/* Page-aligned region exclusively allocated by the caller through P96.
 * The three addresses live in different domains. */
struct IntelRcsRegion {
    volatile uint32_t* cpu;
    uint32_t ggtt;
    uint64_t physical;
    uint32_t bytes;
};

bool locateIntelRcsRegion(struct IntelGraphics* card, const struct IntelScanout* scanout,
    void* allocation, uint32_t allocation_bytes, struct IntelRcsRegion* region);

struct IntelRcsMapping {
    uint64_t address;
    uint64_t physical;
    uint32_t bytes;
    bool writable;
};

/* Return the number of bytes needed for four-level page tables, or zero for
 * invalid input. Mappings must be VA-sorted, disjoint, and owned by the caller. */
uint32_t sizeIntelRcsTables(const struct IntelRcsMapping* mappings, unsigned count);
bool buildIntelRcsTables(const struct IntelRcsRegion* storage,
    const struct IntelRcsMapping* mappings, unsigned count);

#define INTEL_RCS_CONTEXT_PAGES 23U
/* PPHWSP + context image, ring, semaphore, and a separate global HWS. */
#define INTEL_RCS_HWS_OFFSET ((INTEL_RCS_CONTEXT_PAGES + 2U) * 4096U)
#define INTEL_RCS_QUEUE_BYTES (INTEL_RCS_HWS_OFFSET + 4096U)

enum IntelContextState { INTEL_CONTEXT_COLD, INTEL_CONTEXT_INITIALIZING, INTEL_CONTEXT_SAVED };

struct IntelRcsQueue {
    struct IntelRcsRegion storage;
    const struct IntelRcsMapping* mappings;
    unsigned mapping_count;
    uint32_t id, tail, sequence, csb_start;
    enum IntelContextState initial_state;
    unsigned state_mapping;
    uint8_t uncached_mocs, constant_mocs;
    bool pending, pinned, enabled, blitter;
};

struct IntelRcsRegisters {
    void* owner;
    uint32_t (*read)(void* owner, uint32_t reg);
    void (*write)(void* owner, uint32_t reg, uint32_t value);
};

/* An exclusively owned RCS engine, render
 * force-wake reference and serialized caller are prerequisites for submission.
 * power_clock is the owner's valid slice/subslice/EU configuration (RPCS).
 * storage, tables and the immutable mapping list must remain owned until
 * releaseIntelRcsQueue succeeds. */
bool initIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegion* storage,
    const struct IntelRcsRegion* tables, const struct IntelRcsMapping* mappings, unsigned count,
    uint32_t context_id, uint32_t power_clock);

/* batch is a trusted driver-encoded, terminated PPGTT batch in an existing
 * read-only mapping. Both batch data and every resource it references stay
 * pinned until pollIntelRcsQueue succeeds. A timeout leaves them outstanding. */
bool submitIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs,
    unsigned batch_mapping, const struct IntelRcsRegion* commands, uint32_t offset, uint32_t bytes);
bool pollIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, unsigned polls);

/* Bind the PCI owner for register access. Binding these callbacks performs
 * no PCI register transactions. Wake precedes access to the RCS registers. */
bool bindIntelRcsRegisters(struct IntelGraphics* card, struct IntelRcsRegisters* regs);
bool releaseIntelRcsQueue(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, unsigned polls);

struct IntelRenderWake {
    bool requested;
};

/* The exclusive PCI owner serializes these operations. Never release the
 * render power reference while its queue still has a submission in flight. */
bool acquireIntelRenderWake(struct IntelRenderWake* wake, const struct IntelRcsRegisters* regs, unsigned polls);
bool releaseIntelRenderWake(struct IntelRenderWake* wake, const struct IntelRcsRegisters* regs, unsigned polls);

/* Private single-queue scheduler. The caller serializes access, retains
 * the bound PCI device, and keeps all queue memory pinned until close
 * succeeds. A failed open can still require a retry of close. */
struct IntelRcsEngine {
    struct IntelGraphicsPower* power;
    struct IntelGraphicsPower private_power;
    const struct IntelRcsRegisters* regs;
    struct IntelRcsQueue* queue;
    struct IntelRenderWake render;
    uint32_t rps_before, rps_command;
    bool rps_changed;
    bool gt_wake, media_wake, reset_requested, reset_issued, changed;
};

bool openIntelRcsEngine(struct IntelRcsEngine* engine, struct IntelRcsQueue* queue,
    const struct IntelRcsRegisters* regs, unsigned polls);
bool closeIntelRcsEngine(struct IntelRcsEngine* engine, unsigned polls);

/* With the exclusive engine active, qualify its existing GFX/L3 memory policy
 * and URB partition for the first 3D draw. Read-only, apart from the paired
 * temporary GT wake request. A raw MI copy has no such 3D prerequisite. */
bool qualifyIntelKblCache(struct IntelRcsEngine* engine, uint16_t device, uint8_t revision, unsigned polls);
