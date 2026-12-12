/* SPDX-License-Identifier: MPL-2.0 AND MIT
 * Copyright © 2014 Intel Corporation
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
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Authors:
 *	Armin Reese <armin.c.reese@intel.com>
 *	Mika Kuoppala <mika.kuoppala@intel.com>
 */
/* Gen9 initial engine state adapted from Intel IGT tools/null_state_gen/
 * intel_renderstate_gen9.c. The 68k driver builds a little-endian page with
 * four checked 48-bit PPGTT relocations. Intel Kaby Lake PRM, vol. 6,
 * "Engine Context" describes the initial restore-inhibit/save sequence. */
#include "render_context.h"
#include "render_memory.h"

static volatile uint32_t* emit(volatile uint32_t** next, uint32_t opcode, unsigned words)
{
    volatile uint32_t* packet = *next;
    packet[0] = intelGpuWord((opcode << 16) | (words - 2));
    *next += words;
    return packet;
}

uint32_t buildIntelKblInitialState(volatile uint32_t* page, uint32_t capacity, uint64_t address)
{
    if (!page || ((uintptr_t)page & 3) || capacity < 4096 || (address & 4095) || address > (UINT64_C(1) << 47) - 4096) {
        return 0;
    }
    for (unsigned i = 0; i < INTEL_KBL_STATE_BYTES / 4; ++i) {
        page[i] = 0;
    }

    volatile uint32_t* w = page;
    emit(&w, 0x7a00, 6)[1] = intelGpuWord(1U << 24);   /* PIPE_CONTROL */
    *w++ = intelGpuWord(0x69040300);                   /* 3D PIPELINE_SELECT */
    emit(&w, 0x7814, 2)[1] = intelGpuWord(1U << 26);   /* WM */
    emit(&w, 0x7820, 12)[3] = intelGpuWord(1U << 31);  /* PS */
    emit(&w, 0x7813, 4)[3] = intelGpuWord(0x02001808); /* SF */
    emit(&w, 0x781f, 6);                               /* SBE */
    emit(&w, 0x7851, 11);                              /* SBE_SWIZ */
    emit(&w, 0x7810, 9)[3] = intelGpuWord(1U << 16);   /* VS */
    emit(&w, 0x781b, 9)[7] = intelGpuWord(1U << 11);   /* HS */
    emit(&w, 0x7811, 10);                              /* GS */
    emit(&w, 0x781e, 5);                               /* STREAMOUT */
    emit(&w, 0x781d, 11);                              /* DS */
    emit(&w, 0x7812, 4);                               /* CLIP */
    emit(&w, 0x7850, 5);                               /* RASTER */
    emit(&w, 0x781c, 4);                               /* TE */
    emit(&w, 0x780c, 2);                               /* VF */
    emit(&w, 0x7852, 5);                               /* WM_HZ_OP */

    emit(&w, 0x7830, 2)[1] = intelGpuWord((4U << 25) | (1U << 16) | 64);
    for (unsigned i = 1; i < 4; ++i) { /* URB_HS/DS/GS */
        emit(&w, 0x7830 + i, 2)[1] = intelGpuWord(15U << 25);
    }
    for (unsigned i = 0; i < 3; ++i) { /* Binding table, gather and DX9 pools */
        emit(&w, 0x7919 + i, 4);
    }
    for (unsigned i = 0; i < 5; ++i) {
        emit(&w, 0x7912 + i, 2); /* PUSH_CONSTANT_ALLOC */
    }
    static const uint16_t constants[] = {0x7815, 0x7819, 0x781a, 0x7816, 0x7817};
    for (unsigned i = 0; i < 5; ++i) {
        emit(&w, constants[i], 11);
    }
    emit(&w, 0x7849, 3);                          /* VF_INSTANCING */
    emit(&w, 0x784a, 2);                          /* VF_SGVS */
    emit(&w, 0x784b, 2)[1] = intelGpuWord(4);     /* TRIANGLELIST */
    emit(&w, 0x7917, 259)[2] = intelGpuWord(128); /* Empty streamout declarations */
    for (unsigned i = 0; i < 4; ++i) {
        emit(&w, 0x7918, 8)[1] = intelGpuWord(i << 29);
    }

    volatile uint32_t* base = emit(&w, 0x6101, 19);
    static const unsigned relocations[] = {1, 4, 6, 10}; /* General, surface, dynamic, instruction */
    for (unsigned i = 0; i < 4; ++i) {
        unsigned slot = relocations[i];
        base[slot] = intelGpuWord((uint32_t)address | 1);
        base[slot + 1] = intelGpuWord(address >> 32);
    }
    base[8] = intelGpuWord(1); /* Indirect object unused */
    base[12] = base[13] = base[15] = intelGpuWord(4096 | 1);
    base[14] = intelGpuWord(1);
    emit(&w, 0x6102, 3); /* STATE_SIP */
    emit(&w, 0x7900, 4); /* DRAWING_RECTANGLE */
    emit(&w, 0x7805, 8); /* DEPTH_BUFFER */
    for (unsigned i = 0; i < 4; ++i) {
        emit(&w, 0x7904, 4)[1] = intelGpuWord(i << 30); /* CHROMA_KEY */
    }
    emit(&w, 0x7908, 3);  /* LINE_STIPPLE */
    emit(&w, 0x790a, 3);  /* AA_LINE_PARAMETERS */
    emit(&w, 0x7806, 5);  /* STENCIL_BUFFER */
    emit(&w, 0x7807, 5);  /* HIER_DEPTH_BUFFER */
    emit(&w, 0x7804, 3);  /* CLEAR_PARAMS */
    emit(&w, 0x7911, 2);  /* MONOFILTER_SIZE */
    emit(&w, 0x780d, 2);  /* MULTISAMPLE */
    emit(&w, 0x7906, 2);  /* POLY_STIPPLE_OFFSET */
    emit(&w, 0x7907, 33); /* POLY_STIPPLE_PATTERN */
    emit(&w, 0x7902, 17); /* SAMPLER_PALETTE_LOAD0 */
    emit(&w, 0x790c, 17); /* SAMPLER_PALETTE_LOAD1 */
    emit(&w, 0x780a, 5);  /* INDEX_BUFFER */
    volatile uint32_t* buffers = emit(&w, 0x7808, 133);
    for (unsigned i = 0; i < 33; ++i) {
        buffers[1 + i * 4] = intelGpuWord(i << 26 | (1U << 14));
    }
    volatile uint32_t* elements = emit(&w, 0x7809, 69);
    elements[1] = intelGpuWord(1U << 25); /* Valid element, all components zero */
    elements[2] = intelGpuWord(0x22220000);
    emit(&w, 0x7855, 5)[1] = intelGpuWord(15);         /* COMPONENT_PACKING */
    *w++ = intelGpuWord(0x680b0001);                   /* VF_STATISTICS */
    emit(&w, 0x780e, 2)[1] = intelGpuWord(0xe01);      /* CC_STATE_POINTERS */
    emit(&w, 0x7824, 2)[1] = intelGpuWord(0xe41);      /* BLEND_STATE_POINTERS */
    emit(&w, 0x784f, 2)[1] = intelGpuWord(0x80000100); /* PS_EXTRA */
    emit(&w, 0x784d, 2)[1] = intelGpuWord(1U << 30);   /* PS_BLEND */
    for (unsigned stage = 0; stage < 5; ++stage) {
        emit(&w, 0x782b + stage, 2); /* SAMPLER_STATE_POINTERS */
    }
    emit(&w, 0x780f, 2);                          /* SCISSOR_STATE_POINTERS */
    emit(&w, 0x7823, 2)[1] = intelGpuWord(0xea0); /* CC_VIEWPORT */
    emit(&w, 0x7821, 2)[1] = intelGpuWord(0xec0); /* SF_CLIP_VIEWPORT */
    for (unsigned stage = 0; stage < 5; ++stage) {
        emit(&w, 0x7826 + stage, 2); /* BINDING_TABLE_POINTERS */
    }

    /* A single vertex of a triangle list cannot rasterize or touch a screen.
     * The stage pointers reference state after MI_BATCH_BUFFER_END. */
    volatile uint32_t* primitive = emit(&w, 0x7b00, 7);
    primitive[1] = intelGpuWord(4);
    primitive[2] = primitive[4] = intelGpuWord(1);
    *w++ = intelGpuWord(0x05000000);
    for (unsigned i = 0; i < 4; ++i) {
        page[0xe00 / 4 + 2 + i] = intelGpuWord(0x3f800000);
    }
    return (uint32_t)(w - page) * 4;
}

/* Intel Kaby Lake PRM, vol. 16 KBL-0556 and KBL-0572, vol. 2c
 * INDIRECT_CTX and INDIRECT_CTX_OFFSET. The save/flush/restore sequence
 * also follows Intel's MIT intel_lrc.c (Intel Corporation, 2014) and
 * the documented context masks in intel_workarounds.c (Intel Corporation,
 * 2014–2018). The Intel MIT notice is retained above.
 * These are trusted commands: both the ring and indirect batch are in
 * the queue's exclusively owned GGTT region, outside all PPGTT mappings. */
static void prepareWorkarounds(struct IntelRcsQueue* queue)
{
    volatile uint32_t* ring = queue->storage.cpu + INTEL_RCS_CONTEXT_PAGES * 1024;
    uint32_t scratch = queue->storage.ggtt + (INTEL_RCS_CONTEXT_PAGES + 1U) * 4096;
    volatile uint32_t* indirect = ring + 1024 + 256 / 4;

    /* The initial ring slot runs before restore of prior 3D state is
     * permitted. Update only the selected bits of these masked registers. */
    const uint32_t setup[16] = {
        0, 0x11000007,
        0x7004, 0x00420042, /* STC 4x4 and partial resolve in VC disabled */
        0x7300, 0x80308030, /* Force noncoherent HDC and context save/restore */
        0x7014, 0x01000100, /* G0 push-constant replay workaround */
        0xe100, 0x00100010  /* SBE subslice cache dispatch-port sharing off */
    };
    for (unsigned i = 0; i < sizeof(setup) / sizeof(*setup); ++i) {
        ring[i] = intelGpuWord(setup[i]);
    }

    /* Save the actual L3SQCREG4 before enabling coherent-line flush. The
     * controller restores the saved value even if firmware's other bits
     * differ from reset. Post-sync and register spill use different lines;
     * neither touches the queue completion sequence in the first line. */
    const uint32_t restore[48] = {
        0x04000000,                         /* MI_ARB_ON_OFF: disable */
        0x12400002, 0xb118, scratch + 64, 0, /* MI_STORE_REGISTER_MEM, GGTT */
        0, 0x11000001, 0xb118, 0x40600000,
        0x7a000004, 0x00100020, 0, 0, 0, 0,  /* CS stall + DC flush */
        0x14c00002, 0xb118, scratch + 64, 0, /* MI_LOAD_REGISTER_MEM, GGTT */
        0x7a000004, 0x09104000, scratch + 128, 0, 0, 0, /* clear SLM, post-sync */
        0, 0x11000005,
        0x7014, 0x10000000, /* allow gather on shader changes */
        0x2088, 0x00020002, /* clipper provoking-vertex fix */
        0x2090, 0x10001000, /* SF provoking-vertex fix */
        0, 0x04000001       /* re-enable arbitration, pad with MI_NOOP */
    };
    for (unsigned i = 0; i < sizeof(restore) / sizeof(*restore); ++i) {
        indirect[i] = intelGpuWord(restore[i]);
    }

    volatile uint32_t* image = queue->storage.cpu + 1024;
    image[27] = intelGpuWord((scratch + 256) | (sizeof(restore) / 64));
    image[29] = intelGpuWord(0x26U << 6);
}

bool prepareIntelKblColorContext(struct IntelRcsQueue* queue, const struct IntelRcsRegisters* regs, uint16_t device_id,
    unsigned mapping, const struct IntelRcsRegion* storage, unsigned polls)
{
    if (device_id != 0x5917 || !polls || !queue || queue->blitter || !queue->pinned || !queue->uncached_mocs || !queue->enabled || !queue->storage.cpu ||
        !queue->mappings || mapping >= queue->mapping_count || !regs || !regs->owner || !regs->read || !regs->write ||
        !storage || !storage->cpu) {
        return false;
    }

    const struct IntelRcsMapping* map = &queue->mappings[mapping];
    if (map->writable || map->bytes != 4096 || storage->bytes < map->bytes || map->physical != storage->physical ||
        (storage->ggtt & 4095) || ((uintptr_t)storage->cpu & 3)) {
        return false;
    }
    if (queue->initial_state != INTEL_CONTEXT_COLD) {
        if (mapping != queue->state_mapping) {
            return false;
        }
        if (queue->initial_state == INTEL_CONTEXT_SAVED) {
            return true;
        }
        return pollIntelRcsQueue(queue, regs, polls);
    }
    if (queue->pending || queue->sequence || queue->tail) {
        return false;
    }

    uint32_t length = buildIntelKblInitialState(storage->cpu, map->bytes, map->address);
    if (!length) {
        return false;
    }
    prepareWorkarounds(queue);
    queue->state_mapping = mapping;
    queue->initial_state = INTEL_CONTEXT_INITIALIZING;
    if (!submitIntelRcsQueue(queue, regs, mapping, storage, 0, length)) {
        queue->initial_state = INTEL_CONTEXT_COLD;
        queue->storage.cpu[1024 + 27] = 0;
        queue->storage.cpu[1024 + 29] = 0;
        return false;
    }
    return pollIntelRcsQueue(queue, regs, polls);
}
