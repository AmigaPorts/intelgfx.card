/* SPDX-License-Identifier: MPL-2.0 */
#include "render_target.h"
#include "render_memory.h"

static uint32_t floatWord(float value)
{
    union { float f; uint32_t u; } word = {.f = value};
    return intelGpuWord(word.u);
}

/* Surface dimensions are positive integers up to 16384. Their IEEE-754
 * encodings are exact, including the viewport's half-pixel translations.
 * Build those wire values without a floating-point runtime in the Resident. */
static uint32_t dimensionBits(uint32_t pixels, unsigned halve)
{
    if (!pixels) {
        return 0;
    }

    unsigned exponent = 31U - __builtin_clz(pixels);
    uint32_t fraction = (pixels << (23 - exponent)) & 0x7fffff;
    return (127U + exponent - halve) << 23 | fraction;
}

bool encodeIntelOffscreenTarget(const struct IntelRenderSurface* target,
    unsigned x, unsigned y, unsigned width, unsigned height, bool flip_y,
    uint32_t surface_offset, uint32_t dynamic_offset, struct IntelOffscreenState* state)
{
    /* The PS binding-table pointer on Gen9 has only 16 address bits.
     * The table follows the 64-byte target state within the surface heap. */
    if (!target || !state || !width || !height || x >= target->width || y >= target->height ||
        width > target->width - x || height > target->height - y || ((surface_offset | dynamic_offset) & 63) ||
        surface_offset > 0xffc0U - 64 || dynamic_offset > UINT32_MAX - 191) {
        return false;
    }

    if (!encodeIntelRenderSurface(target, (uint8_t*)state->surface)) {
        return false;
    }
    state->surface[16] = intelGpuWord(surface_offset);
    for (unsigned i = 17; i < 24; ++i) {
        state->surface[i] = 0;
    }

    for (unsigned i = 0; i < 48; ++i) {
        state->dynamic[i] = 0;
    }
    /* SF_CLIP_VIEWPORT, CC_VIEWPORT and SCISSOR_RECT. The guardband is
     * the canonical clip volume. Color rendering uses GL's -W to W clip Z. */
    uint32_t half_width = dimensionBits(target->width, 1);
    uint32_t half_height = dimensionBits(target->height, 1);
    state->dynamic[0] = intelGpuWord(half_width);
    state->dynamic[1] = intelGpuWord(half_height | (flip_y ? 0x80000000U : 0));
    state->dynamic[2] = floatWord(0.5f);
    state->dynamic[3] = intelGpuWord(half_width);
    state->dynamic[4] = intelGpuWord(half_height);
    state->dynamic[5] = floatWord(0.5f);
    state->dynamic[8] = floatWord(-1.0f);
    state->dynamic[9] = floatWord(1.0f);
    state->dynamic[10] = floatWord(-1.0f);
    state->dynamic[11] = floatWord(1.0f);
    state->dynamic[13] = intelGpuWord(dimensionBits(target->width - 1, 0));
    state->dynamic[15] = intelGpuWord(dimensionBits(target->height - 1, 0));
    state->dynamic[17] = floatWord(1.0f);

    state->dynamic[24] = intelGpuWord(y << 16 | x);
    state->dynamic[25] = intelGpuWord((y + height - 1) << 16 | (x + width - 1));

    /* One writable normalized-color target. No blending, logic op, or
     * per-component write masks. Clamp to the attachment's format. */
    state->dynamic[32] = intelGpuWord(1U << 24); /* Alpha test disabled */
    state->dynamic[34] = intelGpuWord(0xb); /* Pre/post clamp, RT format */

    state->commands[0] = intelGpuWord(0x782a0000); /* 3DSTATE_BINDING_TABLE_POINTERS_PS */
    state->commands[1] = intelGpuWord(surface_offset + 64);
    state->commands[2] = intelGpuWord(0x78210000); /* 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP */
    state->commands[3] = intelGpuWord(dynamic_offset);
    state->commands[4] = intelGpuWord(0x78230000); /* 3DSTATE_VIEWPORT_STATE_POINTERS_CC */
    state->commands[5] = intelGpuWord(dynamic_offset + 64);
    state->commands[6] = intelGpuWord(0x780f0000); /* 3DSTATE_SCISSOR_STATE_POINTERS */
    state->commands[7] = intelGpuWord(dynamic_offset + 96);
    state->commands[8] = intelGpuWord(0x78240000); /* 3DSTATE_BLEND_STATE_POINTERS */
    state->commands[9] = intelGpuWord((dynamic_offset + 128) | 1);
    return true;
}
