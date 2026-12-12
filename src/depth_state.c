/* SPDX-License-Identifier: MPL-2.0 */
#include "render_memory.h"
#include "depth_state.h"

static bool compareCode(uint32_t value, uint32_t* code)
{
    /* GLES comparison values run from NEVER (0x0200) through ALWAYS. */
    if (value < 0x0200 || value > 0x0207) {
        return false;
    }

    *code = (value - 0x0200 + 1) & 7;
    return true;
}

static bool operationCode(uint32_t value, uint32_t* code)
{
    switch (value) {
        case 0x1e00: *code = 0; break; /* KEEP */
        case 0:      *code = 1; break; /* ZERO */
        case 0x1e01: *code = 2; break; /* REPLACE */
        case 0x1e02: *code = 3; break; /* INCR */
        case 0x1e03: *code = 4; break; /* DECR */
        case 0x8507: *code = 5; break; /* INCR_WRAP */
        case 0x8508: *code = 6; break; /* DECR_WRAP */
        case 0x150a: *code = 7; break; /* INVERT */
        default: return false;
    }
    return true;
}

static bool faceCode(const struct IntelStencilFace* face, uint32_t* value)
{
    uint32_t compare, fail, depth_fail, pass;
    if (!compareCode(face->compare, &compare) || !operationCode(face->fail, &fail) ||
        !operationCode(face->depth_fail, &depth_fail) || !operationCode(face->pass, &pass)) {
        return false;
    }

    *value = compare | (pass << 3) | (depth_fail << 6) | (fail << 9);
    return true;
}


bool encodeIntelDepthState(const struct IntelDepthState* state, uint32_t* words, size_t count)
{
    if (!state || !words || count < 4) {
        return false;
    }

    uint32_t control = 0, masks = 0, references = 0;
    if (state->depth_test) {
        uint32_t compare;
        if (!compareCode(state->compare, &compare)) {
            return false;
        }
        control |= 2U | (compare << 5) | (state->depth_write ? 1U : 0U);
    }

    if (state->stencil_test) {
        uint32_t front, back;
        if (!faceCode(&state->front, &front) || !faceCode(&state->back, &back)) {
            return false;
        }
        control |= 24U | ((front & 7) << 8) | ((front >> 3) << 23) |
            ((back & 7) << 20) | ((back >> 3) << 11);
        if (state->front.write_mask || state->back.write_mask) {
            control |= 4U;
        }
        masks = ((uint32_t)state->front.compare_mask << 24) | ((uint32_t)state->front.write_mask << 16) |
            ((uint32_t)state->back.compare_mask << 8) | state->back.write_mask;
        references = ((uint32_t)state->front.reference << 8) | state->back.reference;
    }

    words[0] = intelGpuWord(0x784e0002); /* 3DSTATE_WM_DEPTH_STENCIL */
    words[1] = intelGpuWord(control);
    words[2] = intelGpuWord(masks);
    words[3] = intelGpuWord(references);
    return true;
}
