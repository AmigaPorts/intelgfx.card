/* SPDX-License-Identifier: MPL-2.0 */
#include "render_resources.h"

static bool addVersion(struct IntelHeldResources* held, struct IntelResourceGeneration* version,
    enum IntelResourceKind kind)
{
    bool image = version && version->kind == INTEL_RESOURCE_COLOR_IMAGE &&
        (kind == INTEL_RESOURCE_TARGET || kind == INTEL_RESOURCE_TEXTURE);

    if (!version || !version->references || version->references == UINT32_MAX ||
        (version->kind != kind && !image) || !version->destroy) {
        return false;
    }
    for (unsigned i = 0; i < held->count; ++i) {
        if (held->versions[i] == version) {
            return true;
        }
    }
    held->versions[held->count++] = version;
    return true;
}

bool holdIntelDrawResources(struct IntelHeldResources* held, const struct IntelDrawResources* draw)
{
    if (!held || held->count || !draw || draw->texture_count > 16) {
        return false;
    }
    struct IntelHeldResources next = {0};
    if (!addVersion(&next, draw->program, INTEL_RESOURCE_PROGRAM) ||
        !addVersion(&next, draw->vertices, INTEL_RESOURCE_VERTICES) ||
        !addVersion(&next, draw->target, INTEL_RESOURCE_TARGET) ||
        (draw->uniforms && !addVersion(&next, draw->uniforms, INTEL_RESOURCE_UNIFORMS))) {
        return false;
    }
    for (unsigned i = 0; i < draw->texture_count; ++i) {
        if (draw->textures[i] == draw->target || !addVersion(&next, draw->textures[i], INTEL_RESOURCE_TEXTURE)) {
            return false;
        }
    }
    for (unsigned i = 0; i < next.count; ++i) {
        ++next.versions[i]->references;
        held->versions[i] = next.versions[i];
    }
    held->count = next.count;
    return true;
}

void dropIntelGeneration(struct IntelResourceGeneration* v)
{
    if (v && v->references && --v->references == 0) {
        v->destroy(v);
    }
}

void releaseIntelDrawResources(void* snapshot)
{
    struct IntelHeldResources* held = snapshot;
    while (held && held->count) {
        dropIntelGeneration(held->versions[--held->count]);
    }
}
