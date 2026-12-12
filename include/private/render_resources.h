/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum IntelResourceKind {
    INTEL_RESOURCE_PROGRAM, INTEL_RESOURCE_VERTICES, INTEL_RESOURCE_UNIFORMS,
    INTEL_RESOURCE_TEXTURE, INTEL_RESOURCE_TARGET, INTEL_RESOURCE_COLOR_IMAGE
};

/* A generation owns an immutable suballocation, compiled program or target
 * backing. Its initial reference belongs to the context name/attachment.
 * Retiring on the worker can return driver-owned storage; task-affine OS
 * locks must be reaped by the task that acquired them. All operations are
 * serialized by the renderer's lock. */
struct IntelResourceGeneration {
    enum IntelResourceKind kind;
    uint32_t references;
    void (*destroy)(struct IntelResourceGeneration*);
};

struct IntelDrawResources {
    struct IntelResourceGeneration* program;
    struct IntelResourceGeneration* vertices;
    struct IntelResourceGeneration* uniforms;
    struct IntelResourceGeneration* target;
    struct IntelResourceGeneration* textures[16];
    unsigned texture_count;
};

struct IntelHeldResources {
    struct IntelResourceGeneration* versions[20];
    unsigned count;
};

bool holdIntelDrawResources(struct IntelHeldResources* held, const struct IntelDrawResources* draw);
void releaseIntelDrawResources(void* held);
void dropIntelGeneration(struct IntelResourceGeneration* version);
