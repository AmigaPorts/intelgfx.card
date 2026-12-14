/* SPDX-License-Identifier: MPL-2.0 */
#include "render_fixture.h"
#include "blitter_fixture.h"
#include "render_batch.h"
#include "render_stream.h"
#include <intelgfx/program.h>
#include "check-owner-header.h"
#include <stddef.h>
#include "render_context.h"
#include "render_memory.h"
#include "render_probe.h"
#include "render_fill.h"
#include "scanout.h"
#include <boardinfo.h>
#include <exec/memory.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/pcie.h>

enum { PAGE = 4096, WIDTH = 37, HEIGHT = 29, PITCH = 160, TARGET_SKIP = 64, POLLS = 8192 };
enum { BATCH, VERTICES, TARGET, SYNC, INITIAL, TEXTURE, HEAP1, HEAP2, HEAP3, STREAM1, STREAM2, MAPS };
enum { QUAD_PIXEL = 0xffff0000U, TRI_PIXEL = 0xff0000ffU, GUARD_PIXEL = 0xc3c3c3c3U };

struct IntelFixture {
    struct IntelOwnerFixture worker;
    void* allocation;
    struct IntelRcsProbe copy;
    struct IntelRcsEngine engine;
    struct IntelRcsQueue queue;
    struct IntelRcsMapping maps[MAPS];
    struct IntelRcsEngine blit_engine;
    struct IntelRcsQueue blit_queue;
    struct IntelRcsMapping blit_maps[3];
    unsigned bytes;
    uint8_t bundle[];
};

static struct IntelRcsRegion region(const struct IntelRcsRegion* all, unsigned offset, unsigned bytes)
{
    return (struct IntelRcsRegion){all->cpu + offset / 4, all->ggtt + offset, all->physical + offset, bytes};
}

static bool overlaps(uint64_t a, uint64_t end_a, uint64_t b, uint64_t end_b)
{
    return a < end_b && b < end_a;
}

/* Return only after verifying the whole writable mapping, including pitch
 * padding and unrendered VRAM on both sides of the actual pixel surface. */
bool checkIntelFixturePixels(const volatile uint32_t* page, bool triangle, struct IntelFixtureReport* r)
{
    r->checked = r->wrong = r->red = r->blue = r->edge = 0;
    for (unsigned i = 0; i < 2 * PAGE / 4; ++i) {
        uint32_t got = intelGpuWord(page[i]);
        uint32_t want = GUARD_PIXEL;
        if (i >= TARGET_SKIP / 4) {
            unsigned pixel = i - TARGET_SKIP / 4;
            int x = pixel % (PITCH / 4);
            int y = pixel / (PITCH / 4);
            if (x >= 3 && x < WIDTH - 3 && y >= 3 && y < HEIGHT - 3) {
                int xx = 2 * x + 1 - WIDTH;
                int yy = 2 * y + 1 - HEIGHT;
                int side = xx * HEIGHT + yy * WIDTH;
                want = QUAD_PIXEL;
                if (triangle && 4 * xx > -3 * WIDTH && 4 * yy > -3 * HEIGHT) {
                    if (side < 0) {
                        want = TRI_PIXEL;
                    } else if (side == 0) {
                        ++r->edge;
                        if (got == TRI_PIXEL) {
                            want = TRI_PIXEL;
                        }
                    }
                }
            }
        }
        ++r->checked;
        if (want != got) {
            ++r->wrong;
        } else if (got == TRI_PIXEL) {
            ++r->red;
        } else if (got == QUAD_PIXEL) {
            ++r->blue;
        }
    }
    return !r->wrong;
}

static void writeVertices(volatile uint32_t* v)
{
    static const float points[][2] = {{-.75f, -.75f}, {.75f, -.75f}, {-.75f, .75f}};
    /* The fill owns the first three vertices until its fence retires. */
    v += 15;
    for (unsigned i = 0; i < 3; ++i) {
        union { float f; uint32_t u; } x = {.f = points[i][0]}, y = {.f = points[i][1]};
        *v++ = intelGpuWord(x.u);
        *v++ = intelGpuWord(y.u);
        *v++ = 0;
        *v++ = intelGpuWord(0x3f800000);
        *v++ = intelGpuWord(TRI_PIXEL);
    }
}

#include "texture-kernels.h"

/* Evaluate the same nearest-filtered 2x2 image as the reference application.
 * On the exact sampling/coverage edges accept only the two adjacent texels
 * (or clear for a geometric edge). All other guard and payload words are exact. */
enum TestChannels { CHANNELS_IDENTITY, CHANNELS_SWAPPED, CHANNELS_SPLIT };
enum { CHANNEL_SPLIT_X = 18 };

static bool texturePixels(const volatile uint32_t* page, enum TestChannels channels, struct IntelFixtureReport* r)
{
    static const uint32_t texels[4] = {0xff0000ff, 0xff00ff00, 0xff00ffff, 0xffffffff};
    unsigned hits[4] = {0};
    r->checked = r->wrong = r->red = r->blue = r->edge = 0;
    for (unsigned i = 0; i < 2 * PAGE / 4; ++i) {
        uint32_t got = intelGpuWord(page[i]);
        int pos = (int)i - TARGET_SKIP / 4;
        int x = pos < 0 ? -1 : pos % (PITCH / 4), y = pos < 0 ? -1 : pos / (PITCH / 4);
        int xx = 2*x + 1 - WIDTH, yy = 2*y + 1 - HEIGHT;
        int side = xx * HEIGHT + yy * WIDTH;
        bool inside_scissor = x >= 3 && x < WIDTH-3 && y >= 3 && y < HEIGHT-3;
        bool inside = inside_scissor && 4*xx >= -3*WIDTH && 4*yy >= -3*HEIGHT && side <= 0;
        bool valid = got == (inside_scissor ? QUAD_PIXEL : GUARD_PIXEL) && (!inside || !side);
        if (inside) {
            unsigned base = (xx > 0) | ((yy > 0) << 1);
            for (unsigned t=0; t<4; ++t) {
                unsigned changed = base ^ t;
                if ((changed & 1 && xx != 0) || (changed & 2 && yy != 0)) continue;
                uint32_t expected = texels[t];
                if (channels == CHANNELS_SWAPPED || (channels == CHANNELS_SPLIT && x >= CHANNEL_SPLIT_X)) {
                    expected = (expected & 0xffff0000U) | ((expected & 255) << 8) | ((expected >> 8) & 255);
                }
                if (got == expected) { valid=true; ++hits[t]; }
            }
            if (!side || !xx || !yy) ++r->edge;
        }
        ++r->checked;
        if (!valid) ++r->wrong;
        if (got == QUAD_PIXEL) ++r->blue;
    }
    r->red = hits[0];
    return !r->wrong && hits[0] && hits[1] && hits[2];
}

struct FixtureLease {
    unsigned number;
    unsigned* mask;
};

static void retireFixtureDraw(void* object)
{
    struct FixtureLease* lease = object;
    *lease->mask |= 1U << lease->number;
}

static bool qualifyTexture(struct IntelFixture* f, const struct IntelRcsRegion* areas,
    struct IntelOffscreenBatch* b, const struct IntelRenderSurface* target,
    const struct IntelUrbLimits* limits, struct IntelFixtureReport* r)
{
    const struct IntelLinkedColor program = {
        .vs={texture_vs,sizeof(texture_vs),2}, .ps8={texture_ps8,sizeof(texture_ps8),4},
        .ps16={texture_ps16,sizeof(texture_ps16),6}, .vs_read_length=1, .vue_slots=3,
        .first_pair=1, .input_count=1, .barycentric_modes=1, .vector_mask=true, .texture_count=1
    };
    static const struct IntelVertexElement attr[]={{0, INTEL_VERTEX_FLOAT4},{16, INTEL_VERTEX_FLOAT2}};
    struct IntelVertexDraw draw={.address=f->maps[VERTICES].address, .size=72, .count=3, .stride=24,
        .mocs_index=limits->mocs_index,.elements=attr,.element_count=2,.x0=3,.y0=3,.x1=WIDTH-3,.y1=HEIGHT-3};
    struct IntelTextureBinding tex = {
        .image = {f->maps[TEXTURE].address + 64, 256, 2, 2, 8, INTEL_RENDER_RGBA8, limits->mocs_index},
        .sampler = {.u = INTEL_TEXTURE_REPEAT, .v = INTEL_TEXTURE_REPEAT},
        .mapping = TEXTURE,
        .levels = 1
    };
    static const uint32_t texels[]={0xff0000ff,0xff00ff00,0xff00ffff,0xffffffff};
    for (unsigned i=0;i<PAGE/4;++i) areas[TEXTURE].cpu[i]=GUARD_PIXEL;
    for (unsigned i=0;i<4;++i) areas[TEXTURE].cpu[16+i]=intelGpuWord(texels[i]);
    for (unsigned i=0;i<3;++i) {
        volatile uint32_t* v=areas[VERTICES].cpu + i*6;
        v[0]=intelGpuWord(i==1 ? 0x3f400000 : 0xbf400000);
        v[1]=intelGpuWord(i==2 ? 0x3f400000 : 0xbf400000);
        v[2]=0; v[3]=intelGpuWord(0x3f800000);
        v[4]=i==1 ? intelGpuWord(0x3f800000) : 0;
        v[5]=i==2 ? intelGpuWord(0x3f800000) : 0;
    }
    b->textures=&tex; b->texture_count=1;
    unsigned retired = 0;
    struct FixtureLease refs[4];
    struct IntelDrawHeap heaps[4];
    struct IntelStreamDraw records[2][2];
    struct IntelDrawStream frames[2] = {0};
    struct IntelDrawStreams streams = {0};
    static const unsigned sources[] = {BATCH, HEAP1, HEAP2, HEAP3};
    static const unsigned edges[] = {3, 10, 18, 26, WIDTH - 3};
    for (unsigned i = 0; i < 4; ++i) {
        heaps[i] = (struct IntelDrawHeap){sources[i], areas[sources[i]]};
        refs[i] = (struct FixtureLease){i, &retired};
    }
    for (unsigned i = 0; i < 2; ++i) {
        unsigned map = STREAM1 + i;
        frames[i] = (struct IntelDrawStream){.upload = areas[map], .mapping = map, .records = records[i], .capacity = 2};
    }
    if (!initIntelDrawStreams(&streams, &f->queue, &f->copy.regs, frames, 2, heaps, 4)) return false;
    unsigned initial_fence = f->queue.sequence;
    for (unsigned i = 0; i < 4; ++i) {
        b->batch = sources[i];
        b->upload = areas[b->batch];
        draw.x0 = edges[i];
        draw.x1 = edges[i + 1];
        struct IntelDrawLease lease = {&refs[i], retireFixtureDraw};
        if (queueIntelDraw(&streams, lease, b, target, &draw, &program, limits, false) != 1 + i / 2) return false;
        /* One ELSP submit. Complete the next group without any poll or barrier. */
        if (i == 1 && (!serviceIntelDraws(&streams) || !streams.running)) return false;
    }
    if (retired || streams.used != 2 || f->queue.sequence != initial_fence + 1) return false;
    /* This diagnostic explicitly synchronizes before reading back private VRAM. */
    for (unsigned i = 0; i < POLLS && streams.completed < 2; ++i) {
        if (!serviceIntelDraws(&streams)) return false;
    }
    if (streams.completed != 2 || retired != 15 || streams.used || streams.running ||
        f->queue.sequence != initial_fence + 2) return false;
    r->sequence=f->queue.sequence;
    if (!texturePixels(areas[TARGET].cpu, CHANNELS_IDENTITY, r)) return false;
    for (unsigned i=0;i<PAGE/4;++i) {
        uint32_t expected=(i>=16 && i<20) ? texels[i-16] : GUARD_PIXEL;
        if (intelGpuWord(areas[TEXTURE].cpu[i]) != expected) { ++r->wrong; return false; }
        ++r->checked;
    }
    return true;
}

static void releaseOwnerGeneration(struct IntelResourceGeneration* v)
{
    struct IntelOwnerFixture* f;
    size_t off;
    switch (v->kind) {
        case INTEL_RESOURCE_TARGET: off = offsetof(struct IntelOwnerFixture, target); break;
        case INTEL_RESOURCE_PROGRAM: off = offsetof(struct IntelOwnerFixture, program); break;
        case INTEL_RESOURCE_TEXTURE: off = offsetof(struct IntelOwnerFixture, texture); break;
        case INTEL_RESOURCE_VERTICES: off = offsetof(struct IntelOwnerFixture, vertices); break;
        default: return;
    }
    f = (struct IntelOwnerFixture*)((char*)v - off);
    struct ExecBase* SysBase = f->owner.service.exec;
    if (FindTask(NULL) == &f->owner.service.task) {
        ++f->worker_releases;
    }
    ++f->freed;
}

static bool sameSymbol(const char* lhs, const char* rhs)
{
    while (*lhs && *lhs == *rhs) {
        ++lhs;
        ++rhs;
    }
    return *lhs == *rhs;
}

static bool reflectedElements(const struct IntelProgramReflection* reflection, struct IntelVertexElement attr[2])
{
    if (!reflection || !reflection->count) {
        attr[0] = (struct IntelVertexElement){0, INTEL_VERTEX_FLOAT4};
        attr[1] = (struct IntelVertexElement){16, INTEL_VERTEX_FLOAT2};
        return true;
    }

    unsigned set = 0;
    for (unsigned i = 0; i < reflection->count; ++i) {
        struct IntelProgramSymbol symbol;
        if (!getIntelProgramSymbol(reflection, i, &symbol)) {
            return false;
        }
        if (symbol.kind != INTEL_PROGRAM_ATTRIBUTE) {
            continue;
        }
        unsigned slot = symbol.placement[0];
        if (symbol.array_size != 1 || slot >= 2 || (set & (1U << slot))) {
            return false;
        }
        if (symbol.type == 0x8b52 && sameSymbol(symbol.name, "position")) {
            attr[slot] = (struct IntelVertexElement){0, INTEL_VERTEX_FLOAT4};
        } else if (symbol.type == 0x8b50 && sameSymbol(symbol.name, "uv")) {
            attr[slot] = (struct IntelVertexElement){16, INTEL_VERTEX_FLOAT2};
        } else {
            return false;
        }
        set |= 1U << slot;
    }
    return set == 3 && attr[0].offset != attr[1].offset;
}

static int channelWord(const struct IntelProgramReflection* reflection)
{
    if (!reflection || !reflection->count) {
        return 0;
    }

    for (unsigned i = 0; i < reflection->count; ++i) {
        struct IntelProgramSymbol symbol;
        if (getIntelProgramSymbol(reflection, i, &symbol) &&
            symbol.kind == INTEL_PROGRAM_UNIFORM && symbol.type == 0x8b52 &&
            symbol.array_size == 2 && symbol.placement[1] == 0 &&
            sameSymbol(symbol.name, "channels[0]")) {
            return 4; /* The fixture reads the second vec4. */
        }
    }
    return -1;
}

static bool runOwnerFixture(struct IntelOwnerFixture* f, struct IntelGraphics* hardware,
    const struct IntelScanout* fb, struct BoardInfo* board, struct IntelFixtureReport* r,
    const struct IntelLinkedColor* program, const struct IntelProgramReflection* reflection,
    enum TestChannels channels)
{
    struct IntelVertexElement attr[2];
    if (!reflectedElements(reflection, attr)) {
        r->step = INTEL_FIXTURE_PROGRAM_FORMAT;
        return false;
    }

    struct ExecBase* SysBase = hardware->exec;
    bool uniforms = channels == CHANNELS_SPLIT;
    int channel = uniforms ? channelWord(reflection) : 0;
    if (channel < 0) {
        r->step = INTEL_FIXTURE_PROGRAM_FORMAT;
        return false;
    }
    const struct IntelUploadBudget budget = {
        .instructions = 4096, .vertices = 4096, .texels = 4096, .uniforms = uniforms ? 128 : 0, .programs = 4096
    };
    struct IntelRenderOwner* o = &f->owner;
    r->id = INTEL_FIXTURE_ID;
    r->step = INTEL_FIXTURE_ALLOC;
    f->client = FindTask(NULL);
    f->allocated = board->AllocCardMem(board, 2 * PAGE + 63, FALSE, FALSE, 0, NULL, RGBFB_NONE);
    if (!f->allocated || !openIntelRenderOwner(o, hardware, fb, board, &budget, NULL, POLLS)) {
        return false;
    }
    volatile uint32_t* page = (volatile uint32_t*)(((uintptr_t)f->allocated + 63) & ~(uintptr_t)63);
    for (unsigned i = 0; i < 2048; ++i) {
        int pos = (int)i - TARGET_SKIP / 4;
        int x = pos < 0 ? -1 : pos % (PITCH / 4), y = pos < 0 ? -1 : pos / (PITCH / 4);
        page[i] = intelGpuWord((x >= 3 && x < WIDTH-3 && y >= 3 && y < HEIGHT-3) ? QUAD_PIXEL : GUARD_PIXEL);
    }
    f->image = (struct RenderInfo){.Memory=(void*)(page + TARGET_SKIP/4), .BytesPerRow=PITCH, .RGBFormat=RGBFB_R8G8B8A8};
    f->target = (struct IntelP96Target){{INTEL_RESOURCE_TARGET,1,releaseOwnerGeneration},&f->image,WIDTH,HEIGHT,NULL};
    f->program = (struct IntelP96Program){
        .generation = {INTEL_RESOURCE_PROGRAM, 1, releaseOwnerGeneration},
        .linked = {.vs={texture_vs,sizeof(texture_vs),2}, .ps8={texture_ps8,sizeof(texture_ps8),4},
        .ps16={texture_ps16,sizeof(texture_ps16),6}, .vs_read_length=1, .vue_slots=3,
        .first_pair=1,.input_count=1,.barycentric_modes=1,.vector_mask=true,.texture_count=1}};
    if (program) {
        f->program.linked = *program;
    }
    f->vertices = (struct IntelP96Vertices){{INTEL_RESOURCE_VERTICES,1,releaseOwnerGeneration},
        o->workspace.maps[INTEL_RENDER_VERTICES].address,72};
    f->texture = (struct IntelP96Texture){
        .generation = {INTEL_RESOURCE_TEXTURE, 1, releaseOwnerGeneration},
        .image = {o->workspace.maps[INTEL_RENDER_TEXELS].address + 64, 256, 2, 2, 8,
            INTEL_RENDER_RGBA8, o->limits.mocs_index},
        .mapping = INTEL_RENDER_TEXELS,
        .levels = 1
    };
    struct IntelP96Sampler sampler = {
        .texture = &f->texture,
        .sampler = {.u = INTEL_TEXTURE_REPEAT, .v = INTEL_TEXTURE_REPEAT}
    };
    volatile uint32_t* texels=o->workspace.storage[INTEL_RENDER_TEXELS].cpu;
    for (unsigned i=0;i<1024;++i) texels[i]=GUARD_PIXEL;
    static const uint32_t tex[] = {0xff0000ff,0xff00ff00,0xff00ffff,0xffffffff};
    for (unsigned i=0;i<4;++i) texels[i+16]=intelGpuWord(tex[i]);
    for (unsigned i=0;i<3;++i) {
        volatile uint32_t* v=o->workspace.storage[INTEL_RENDER_VERTICES].cpu + i*6;
        v[0]=intelGpuWord(i==1 ? 0x3f400000 : 0xbf400000);
        v[1]=intelGpuWord(i==2 ? 0x3f400000 : 0xbf400000);
        v[2]=0; v[3]=intelGpuWord(0x3f800000);
        v[4]=i==1 ? intelGpuWord(0x3f800000) : 0;
        v[5]=i==2 ? intelGpuWord(0x3f800000) : 0;
    }
    r->step = INTEL_FIXTURE_RED;
    struct IntelVertexDraw draw={.count=3,.stride=24,.mocs_index=o->limits.mocs_index,
        .elements=attr,.element_count=2,.y0=3,.y1=HEIGHT-3};
    static const unsigned edge[] = {3, 10, CHANNEL_SPLIT_X, 26, WIDTH - 3};
    static const uint32_t transform[] = {
        0x3f800000, 0, 0, 0,
        0, 0x3f800000, 0, 0,
        0, 0, 0x3f800000, 0,
        0, 0, 0, 0x3f800000,
    };
    uint32_t select_channels[8] = {0};
    const struct IntelDrawConstants constants = {{transform, select_channels}, {16, channel + 4}};
    struct DosLibrary* DOSBase=(struct DosLibrary*)OpenLibrary("dos.library",0);
    if (!DOSBase) return false;

    /* Exclude the independent worker until the client has released all its
     * names. It must own all four generations until the final fence. */
    ObtainSemaphore(&o->lock);
    bool accepted=true;
    for (unsigned i=0;i<4;++i) {
        draw.x0=edge[i]; draw.x1=edge[i+1];
        select_channels[channel] = draw.x0 >= CHANNEL_SPLIT_X ? 0x3f800000 : 0;
        if (queueIntelP96Draw(o, &f->target, &f->program, &f->vertices, &draw, &sampler, 1,
                uniforms ? &constants : NULL, false) != 1 + i / 2) {
            accepted=false;
            break;
        }
    }
    if (!flushIntelP96Draws(o)) accepted=false;
    /* The worker starts after this task releases the lock. Each draw must
     * already own the constant words that were current at submission. */
    select_channels[channel] = 0x7f800000;
    dropIntelGeneration(&f->target.generation);
    dropIntelGeneration(&f->texture.generation);
    dropIntelGeneration(&f->vertices.generation);
    dropIntelGeneration(&f->program.generation);
    if (f->freed) accepted=false;
    unsigned before=o->queue.sequence;
    ReleaseSemaphore(&o->lock);

    /* This client sleeps and later observes a software ticket. Its queries
     * never submit work or sample any GPU register. */
    enum IntelDrawStatus status = INTEL_DRAW_UNKNOWN;
    for (unsigned i=0; accepted && i<100; ++i) {
        Delay(1);
        status=queryIntelP96Draws(o,2);
        if (status==INTEL_DRAW_RETIRED || status==INTEL_DRAW_CANCELED || status==INTEL_DRAW_INDETERMINATE) break;
    }
    CloseLibrary((struct Library*)DOSBase);
    if (!accepted || status!=INTEL_DRAW_RETIRED || f->freed!=4 || f->worker_releases!=4 ||
        o->queue.sequence!=before+2) return false;
    r->sequence=o->queue.sequence;
    r->mocs=o->limits.mocs_index;
    if (!texturePixels(page, channels, r)) return false;
    for(unsigned i=0;i<1024;++i) {
        uint32_t expected=(i>=16 && i<20) ? tex[i-16] : GUARD_PIXEL;
        if(intelGpuWord(texels[i])!=expected) ++r->wrong;
        ++r->checked;
    }
    if (!r->wrong) r->step=INTEL_FIXTURE_COMPLETE;
    return !r->wrong;
}

static bool qualifySolidFills(struct IntelFixture* f, const struct IntelRcsRegion* areas,
    const struct IntelOffscreenBatch* buffers, struct IntelRenderSurface* color,
    const struct IntelUrbLimits* limits, struct IntelFixtureReport* r)
{
    /* Neither the fills nor their independent byte-order oracle touch the
     * display. Each pass verifies VRAM before reusing its vertices. */
    for (unsigned cpp = 2; cpp <= 4; cpp += 2) {
        color->format = cpp == 2 ? INTEL_RENDER_RGB565 : INTEL_RENDER_BGRA8;
        r->step = cpp == 2 ? INTEL_FIXTURE_RGB565 : INTEL_FIXTURE_BGRA;
        uint32_t pens[] = {cpp == 2 ? 0x1af8U : 0x4ca773d1U, cpp == 2 ? 0xe50bU : 0x871552d3U};

        for (unsigned i = 0; i < areas[TARGET].bytes / 4; ++i) {
            areas[TARGET].cpu[i] = GUARD_PIXEL;
        }

        for (unsigned pass = 0; pass < 2; ++pass) {
            unsigned x = pass ? 14 : 3;
            unsigned y = pass ? 11 : 4;
            if (!submitIntelRcsFill(&f->queue, &f->copy.regs, buffers, &areas[VERTICES], color,
                    x, y, 23, 18, pens[pass], limits) || !pollIntelRcsQueue(&f->queue, &f->copy.regs, POLLS)) {
                return false;
            }

            r->sequence = f->queue.sequence;
            r->checked = r->wrong = 0;
            for (unsigned i = 0; i < areas[TARGET].bytes / 4; ++i) {
                uint32_t value = intelGpuWord(areas[TARGET].cpu[i]);
                uint32_t expected = 0;
                for (unsigned n = 0; n < 4; ++n) {
                    unsigned addr = 4 * i + n;
                    uint32_t byte = 0xc3;
                    if (addr >= TARGET_SKIP) {
                        unsigned offset = addr - TARGET_SKIP;
                        unsigned col = (offset % PITCH) / cpp;
                        unsigned row = offset / PITCH;
                        bool first = col >= 3 && col < 26 && row >= 4 && row < 22;
                        bool second = pass && col >= 14 && col < 37 && row >= 11 && row < 29;
                        if (first || second) {
                            byte = (pens[second] >> (8 * (cpp - 1 - offset % cpp))) & 255;
                        }
                    }
                    expected |= byte << (8 * n);
                }
                ++r->checked;
                if (value != expected) {
                    ++r->wrong;
                }
            }
            if (r->wrong) {
                return false;
            }
        }
    }

    return true;
}

static void draw(struct IntelFixture* f, const struct IntelRcsRegion* all, uint16_t device, uint8_t revision,
    struct IntelFixtureReport* r)
{
    static const unsigned pages[MAPS] = {[BATCH] = 4, [VERTICES] = 1, [TARGET] = 2, [SYNC] = 1, [INITIAL] = 1, [TEXTURE] = 1, [HEAP1] = 4, [HEAP2] = 4, [HEAP3] = 4, [STREAM1] = 1, [STREAM2] = 1};
    unsigned offset = INTEL_RCS_QUEUE_BYTES + 4 * PAGE;
    unsigned va = 0x10000;
    struct IntelRcsRegion areas[MAPS];
    for (unsigned i = 0; i < MAPS; ++i) {
        unsigned bytes = pages[i] * PAGE;
        areas[i] = region(all, offset, bytes);
        f->maps[i] = (struct IntelRcsMapping){va, areas[i].physical, bytes, i == SYNC || i == TARGET};
        offset += bytes;
        va += bytes;
    }

    r->step = INTEL_FIXTURE_BCS;
    struct IntelRcsRegion control_b = region(all,offset,INTEL_BCS_QUEUE_BYTES);
    offset += INTEL_BCS_QUEUE_BYTES;
    struct IntelRcsRegion table_b = region(all,offset,4*PAGE);
    offset += 4*PAGE;
    struct IntelRcsRegion cmd_b = region(all,offset,PAGE);
    offset += PAGE;
    struct IntelRcsRegion dst_b = region(all,offset,2*PAGE);
    f->blit_maps[0]=(struct IntelRcsMapping){0x10000,cmd_b.physical,PAGE,false};
    f->blit_maps[1]=(struct IntelRcsMapping){0x20000,areas[TARGET].physical,2*PAGE,false};
    f->blit_maps[2]=(struct IntelRcsMapping){0x30000,dst_b.physical,2*PAGE,true};
    if (!initIntelBcsQueue(&f->blit_queue,&control_b,&table_b,f->blit_maps,3,2) ||
        !openIntelBcsEngine(&f->blit_engine,&f->blit_queue,&f->copy.regs,POLLS)) return;

    r->step = INTEL_FIXTURE_QUEUE;
    struct IntelRcsRegion tables = region(all, INTEL_RCS_QUEUE_BYTES, 4 * PAGE);
    /* RPCS zero leaves power configuration to the hardware (KBL PRM 2c). */
    if (!initIntelRcsQueue(&f->queue, all, &tables, f->maps, MAPS, 1, 0) ||
        !openIntelRcsEngine(&f->engine, &f->queue, &f->copy.regs, POLLS)) {
        return;
    }

    r->step = INTEL_FIXTURE_CACHE;
    if (!qualifyIntelKblCache(&f->engine, device, revision, POLLS)) {
        return;
    }

    r->mocs = f->queue.uncached_mocs;
    r->step = INTEL_FIXTURE_CONTEXT;
    if (!prepareIntelKblColorContext(&f->queue, &f->copy.regs, device, INITIAL, &areas[INITIAL], POLLS)) {
        return;
    }
    struct IntelRenderSurface color = {.gpu_address = f->maps[TARGET].address + TARGET_SKIP,
        .allocation_size = HEIGHT * PITCH, .width = WIDTH, .height = HEIGHT, .pitch = PITCH,
        .format = INTEL_RENDER_RGBA8, .mocs_index = r->mocs};
    struct IntelOffscreenBatch buffers = {.batch=BATCH, .vertices=VERTICES, .target=TARGET, .sync=SYNC, .upload=areas[BATCH]};
    static const struct IntelVertexElement attr[] = {{0, INTEL_VERTEX_FLOAT4}, {16, INTEL_VERTEX_RGBA8_UNORM}};
    struct IntelVertexDraw cmd = {.address = f->maps[VERTICES].address, .size = 120, .count = 3, .stride = 20,
        .mocs_index = r->mocs, .elements = attr, .element_count = 2, .x0 = 3, .y0 = 3, .x1 = WIDTH - 3, .y1 = HEIGHT - 3};
    const struct IntelUrbLimits limits = {32768, 128*1024, 64, 1856, 336, 64, r->mocs};

    if (!qualifySolidFills(f, areas, &buffers, &color, &limits, r)) {
        return;
    }
    for (unsigned i = 0; i < areas[TARGET].bytes / 4; ++i) {
        areas[TARGET].cpu[i] = GUARD_PIXEL;
    }
    color.format = INTEL_RENDER_RGBA8;
    writeVertices(areas[VERTICES].cpu);
    for (unsigned pass = 0; pass < 2; ++pass) {
        r->step = pass ? INTEL_FIXTURE_RED : INTEL_FIXTURE_BLUE;
        cmd.first = 3 * pass;
        bool submitted = pass ? submitIntelOffscreenDraw(&f->queue, &f->copy.regs, &buffers, &color,
            &cmd, intelRcsColorProgram(), &limits, false) : submitIntelRcsFill(&f->queue, &f->copy.regs,
            &buffers, &areas[VERTICES], &color, 3, 3, WIDTH - 6, HEIGHT - 6, 0x0000ffff, &limits);

        if (!submitted || !pollIntelRcsQueue(&f->queue, &f->copy.regs, POLLS)) {
            return;
        }
        r->sequence = f->queue.sequence;
        if (!checkIntelFixturePixels(areas[TARGET].cpu, pass != 0, r)) {
            return;
        }
    }
    /* Restore the blue background before the independently checked texture draw. */
    if (!submitIntelRcsFill(&f->queue,&f->copy.regs,&buffers,&areas[VERTICES],&color,3,3,
            WIDTH-6,HEIGHT-6,0x0000ffff,&limits) || !pollIntelRcsQueue(&f->queue,&f->copy.regs,POLLS)) return;
    if (!qualifyTexture(f,areas,&buffers,&color,&limits,r)) return;
    /* The source lives in the render queue's private color mapping. BCS has
     * only a read-only alias. Copy the completed 3D image to another bitmap
     * while both engines remain open. The CPU never writes this image. */
    r->step = INTEL_FIXTURE_DIRECT;
    static const struct IntelBltRect area={0,0,WIDTH,HEIGHT};
    static const struct IntelBltSurface source={1,TARGET_SKIP,PITCH,WIDTH,HEIGHT};
    static const struct IntelBltSurface destination={2,128,PITCH,WIDTH,HEIGHT};
    for (unsigned i=0;i<dst_b.bytes/4;++i) dst_b.cpu[i]=0x4c4c4c4c;
    if (!submitIntelBcsCopy(&f->blit_engine,0,&cmd_b,&source,&destination,
            area,0,0,4,3) ||
        !pollIntelBcsQueue(&f->blit_queue,&f->copy.regs,POLLS)) return;
    if (!f->queue.enabled || !f->blit_queue.enabled || f->blit_queue.sequence!=1) return;
    for (unsigned i=0;i<dst_b.bytes/4;++i) {
        int n=(int)i-128/4;
        uint32_t expected=(n>=0 && n/(PITCH/4)<HEIGHT && n%(PITCH/4)<WIDTH) ?
            areas[TARGET].cpu[TARGET_SKIP/4+n] : 0x4c4c4c4c;
        ++r->checked;
        if (dst_b.cpu[i]!=expected) ++r->wrong;
    }
    if (!r->wrong) r->step = INTEL_FIXTURE_COMPLETE;
}

static bool releaseFixture(struct IntelFixture* f, struct BoardInfo* board)
{
    if (f->blit_queue.blitter && (!closeIntelBcsEngine(&f->blit_engine,POLLS) || !releaseIntelBcsQueue(&f->blit_queue))) {
        return false;
    }
    if (f->queue.blitter) {
        if (!closeIntelBcsEngine(&f->engine, POLLS) || !releaseIntelBcsQueue(&f->queue)) {
            return false;
        }
    } else if (!closeIntelRcsEngine(&f->engine, POLLS) || !releaseIntelRcsQueue(&f->queue, &f->copy.regs, POLLS)) {
        return false;
    }
    if (!releaseIntelRcsProbe(&f->copy, board, POLLS)) {
        return false;
    }
    if (f->allocation) {
        board->FreeCardMem(board, f->allocation);
        f->allocation = NULL;
    }
    if (f->worker.owner.board && !closeIntelRenderOwner(&f->worker.owner,POLLS)) return false;
    if (f->worker.allocated) {
        board->FreeCardMem(board, f->worker.allocated);
        f->worker.allocated = NULL;
    }
    return true;
}

void runIntelFixture(struct IntelFixture** pending, struct IntelGraphics* hardware,
    const struct IntelScanout* scanout, struct BoardInfo* board, uint32_t offset,
    uint32_t pitch, uint32_t request, struct IntelFixtureReport* r, const uint8_t* bundle, uint32_t bundle_bytes)
{
    struct ExecBase* SysBase = hardware->exec;
    bool recover = request == INTEL_TEST_RELEASE;
    r->step = INTEL_FIXTURE_BUSY;
    if (*pending || recover) {
        if (recover && *pending && hardware->device && hardware->device->owner == &hardware->owner &&
            releaseFixture(*pending, board)) {
            FreeMem(*pending, (*pending)->bytes);
            *pending = 0;
            r->step = INTEL_FIXTURE_RELEASED;
        }
        r->retained = *pending != 0;
        return;
    }

    r->step = INTEL_FIXTURE_OWNER;
    struct IntelPlane plane;
    if (!board->AllocCardMem || !board->FreeCardMem || !scanout->active || !pitch ||
        board->MemoryBase != (void*)scanout->memory || board->MemorySize != scanout->memory_size ||
        !hardware->device || hardware->device->owner != &hardware->owner ||
        !readIntelPrimaryPlane(hardware, scanout->panel.pipe, &plane) || !plane.enabled ||
        plane.width != scanout->panel.width || plane.height != scanout->panel.height ||
        (plane.stride & 1023U) * 64U != pitch ||
        (plane.surface & ~4095UL) != ((scanout->gpu_base + offset) & ~4095UL)) {
        return;
    }
    struct Library* PCIEBase = hardware->pci;
    uint16_t pci_command = pci_read_config_word(4, hardware->device);
    uint8_t revision = pci_read_config_byte(8, hardware->device);
    if (hardware->device->vendor != 0x8086 || hardware->device->device != 0x5917 ||
        revision != 7 || pci_command == 0xffff || (pci_command & 6) != 6) {
        return;
    }

    bool uniforms = request == INTEL_TEST_UNIFORM_SPLIT;
    bool dynamic = uniforms || request == INTEL_TEST_SWAPPED_PROGRAM || request == INTEL_TEST_PROGRAM;
    enum TestChannels channels = uniforms ? CHANNELS_SPLIT :
        request == INTEL_TEST_SWAPPED_PROGRAM ? CHANNELS_SWAPPED : CHANNELS_IDENTITY;
    if (dynamic && (!bundle || bundle_bytes < INTEL_PROGRAM_HEADER || bundle_bytes > INTEL_PROGRAM_LIMIT)) {
        r->step = INTEL_FIXTURE_PROGRAM_FORMAT;
        return;
    }

    r->step = INTEL_FIXTURE_ALLOC;
    unsigned bytes = sizeof(struct IntelFixture) + (dynamic ? bundle_bytes : 0);
    struct IntelFixture* f = AllocMem(bytes, MEMF_PUBLIC | MEMF_CLEAR);
    if (!f) {
        return;
    }
    f->bytes = bytes;

    if (dynamic) {
        struct IntelLinkedColor program;
        struct IntelProgramReflection reflection;
        CopyMem((APTR)bundle, f->bundle, bundle_bytes);
        if (!readIntelReflectedProgram(f->bundle, bundle_bytes, &program, &reflection) ||
            program.texture_count != 1 || program.input_count != 1 || program.kills_pixel ||
            program.uniform_words[0] != (uniforms ? 16 : 0) ||
            program.uniform_words[1] != (uniforms ? (program.reflected ? 8 : 4) : 0)) {
            r->step = INTEL_FIXTURE_PROGRAM_FORMAT;
            FreeMem(f, f->bytes);
            return;
        }

        runOwnerFixture(&f->worker, hardware, scanout, board, r, &program, &reflection, channels);
        if (releaseFixture(f, board)) {
            FreeMem(f, f->bytes);
        } else {
            *pending = f;
            r->retained = 1;
        }
        return;
    }

    unsigned needed = request == INTEL_TEST_BLIT ? INTEL_BLT_PROBE_BYTES : INTEL_RCS_QUEUE_BYTES + 35 * PAGE + INTEL_BCS_QUEUE_BYTES;
    f->blit_engine.power = &hardware->power;
    f->engine.power = &hardware->power;
    f->copy.engine.power = &hardware->power;
    unsigned size = needed + PAGE - 1;
    struct IntelRcsRegion all;
    f->allocation = board->AllocCardMem(board, size, FALSE, FALSE, 0, NULL, RGBFB_NONE);
    uint64_t start = (uintptr_t)scanout->memory + (uint64_t)offset;
    uint64_t end = start + (uint64_t)pitch * scanout->panel.height;
    if (f->allocation && bindIntelRcsRegisters(hardware, &f->copy.regs) &&
        locateIntelRcsRegion(hardware, scanout, f->allocation, size, &all) &&
        all.bytes >= needed &&
        !overlaps((uintptr_t)f->allocation, (uintptr_t)f->allocation + (uint64_t)size, start, end)) {
        if (request == INTEL_TEST_BLIT) {
            verifyIntelBcsFixture(&f->queue, &f->engine, &f->copy.regs, f->maps, &all, POLLS, r);
        } else {
            r->step = INTEL_FIXTURE_COPY;
            if (verifyIntelRcsCopy(&f->copy, &all, POLLS) == INTEL_RCS_PROBE_PASSED) {
                draw(f, &all, hardware->device->device, revision, r);
            }
        }
    }
    if (request == INTEL_TEST_DRAW && r->step == INTEL_FIXTURE_COMPLETE && releaseFixture(f, board)) {
        runOwnerFixture(&f->worker, hardware, scanout, board, r, NULL, NULL, CHANNELS_IDENTITY);
    }
    if (releaseFixture(f, board)) {
        FreeMem(f, f->bytes);
    } else {
        *pending = f;
        r->retained = 1;
    }
}
