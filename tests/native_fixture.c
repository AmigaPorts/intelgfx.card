/* SPDX-License-Identifier: MPL-2.0
 * Use the real native finish/target accessors with a retired render queue. */
#include "src/programmable.c"

struct Intel3DContext* nativeFixture(const struct RenderInfo* surface, BOOL ready)
{
    static struct Intel3DDevice card;
    static struct Intel3DContext native;

    card.renderer.ready = ready;
    native.device = &card;
    native.surface = *surface;
    native.target = (struct IntelP96Target){.image=&native.surface,.width=4,.height=3};
    return &native;
}
