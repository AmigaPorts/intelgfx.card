/* SPDX-License-Identifier: MPL-2.0 */
#pragma once
#include "render_owner.h"
#include <boardinfo.h>

struct IntelOwnerFixture {
    struct IntelRenderOwner owner;
    struct IntelP96Program program;
    struct IntelP96Texture texture;
    struct IntelP96Vertices vertices;
    struct IntelP96Target target;
    struct RenderInfo image;
    struct Task* client;
    void* allocated;
    unsigned freed, worker_releases;
};
