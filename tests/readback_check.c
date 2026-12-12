/* SPDX-License-Identifier: MPL-2.0 */
#include "src/rtg3d_trial.c"
#include <stdio.h>
#include <string.h>

/* Linked by the normal Resident, whose linker script is absent in this HUNK. */
const char rom_end = 0;
static unsigned checks, errors, finishes, accesses, scans;
static BOOL finished, allowFinish, allowTarget;
static UBYTE storage[96], output[56], scanout[96];
static struct RenderInfo privateSurface;
static struct TrialContext state;

#define CHECK(v) do { ++checks; if (!(v)) { ++errors; printf("failure line %d: %s\n", __LINE__, #v); } } while (0)

static BOOL finishStub(struct Intel3DContext* native)
{
    CHECK(native == state.native);
    ++finishes;
    finished = allowFinish;
    return allowFinish;
}

static BOOL targetStub(struct Intel3DContext* native, struct RenderInfo* surface)
{
    CHECK(native == state.native && finished);
    ++accesses;
    if (!allowTarget) return FALSE;
    *surface = privateSurface;
    return TRUE;
}

static BOOL forbiddenPresent(struct Intel3DContext* native, const struct RenderInfo* ri,
    WORD sx, WORD sy, WORD dx, WORD dy, WORD w, WORD h)
{
    (void)native; (void)ri; (void)sx; (void)sy; (void)dx; (void)dy; (void)w; (void)h;
    ++scans;
    return FALSE;
}

struct Intel3DContext* nativeFixture(const struct RenderInfo*, BOOL);
static const struct Intel3DInterface recording = {
    .finish=finishStub, .target=targetStub, .present=forbiddenPresent
};

static struct RTG3DTransfer transfer(void)
{
    return (struct RTG3DTransfer){.size=sizeof(struct RTG3DTransfer), .resource=RTG3D_DEFAULT_DRAWABLE,
        .x=1, .y=0, .width=2, .height=2, .rowBytes=13, .byteCount=21, .data=output+3};
}

static void rejected(struct RTG3DTransfer* xfer, LONG expect, unsigned finishCount, unsigned accessCount)
{
    unsigned priorFinish=finishes, priorAccess=accesses;
    UBYTE saved[sizeof(output)]; memcpy(saved, output, sizeof(saved));
    ULONG previous = state.completed;
    CHECK(ops.base.readback(&state,xfer)==expect);
    CHECK(finishes-priorFinish==finishCount && accesses-priorAccess==accessCount);
    CHECK(!memcmp(output,saved,sizeof(output)) && previous==state.completed && !scans);
}

static void checkFormat(RGBFTYPE format, BOOL useNative)
{
    const unsigned cpp = format == RGBFB_R5G6B5PC ? 2 : 4;
    privateSurface = (struct RenderInfo){.Memory=storage,.RGBFormat=format,.BytesPerRow=22};
    memset(storage,0x55,sizeof(storage));
    memset(output,0xa7,sizeof(output));
    memset(scanout,0x29,sizeof(scanout));
    UBYTE want[sizeof(output)]; memcpy(want,output,sizeof(want));
    unsigned k=0;
    for (unsigned top=0;top<3;++top) {
        for (unsigned x=0;x<4;++x,++k) {
            UBYTE* pixel=storage+22*top+x*cpp;
            UBYTE rgba[4]={13+k*14,245-k*17,4+k*11,2+k*23};
            if (cpp==2) {
                unsigned v=((rgba[0]>>3)<<11) | ((rgba[1]>>2)<<5) | (rgba[2]>>3);
                pixel[0]=v; pixel[1]=v>>8;
                rgba[0]=(unsigned)(255.0 * (v>>11) / 31.0+.5);
                rgba[1]=(unsigned)(255.0 * ((v>>5)&63) / 63.0+.5);
                rgba[2]=(unsigned)(255.0 * (v&31) / 31.0+.5);
                rgba[3]=255;
            } else {
                pixel[0]=rgba[format==RGBFB_B8G8R8A8?2:0];
                pixel[1]=rgba[1]; pixel[2]=rgba[format==RGBFB_B8G8R8A8?0:2]; pixel[3]=rgba[3];
            }
            if (top>=1 && (x==1 || x==2)) memcpy(want+3+(2-top)*13+(x-1)*4,rgba,4);
        }
    }

    UBYTE savedImage[sizeof(storage)], savedScreen[sizeof(scanout)];
    memcpy(savedImage,storage,sizeof(storage)); memcpy(savedScreen,scanout,sizeof(scanout));
    struct RTG3DTransfer t=transfer();
    finished=FALSE; state.completed=0; unsigned prior=finishes;
    if (useNative) {
        state.shader.api = &intel3DInterface;
        state.native = nativeFixture(&privateSurface, FALSE);
        rejected(&t, RTG3D_DEVICE_LOST, 0, 0);
        state.native = nativeFixture(&privateSurface, TRUE);
    }
    CHECK(ops.base.readback(&state,&t)==RTG3D_OK && state.completed==state.fence);
    CHECK(finishes==prior+(useNative ? 0 : 1) && !scans);
    CHECK(!memcmp(output,want,sizeof(output)) && !memcmp(storage,savedImage,sizeof(storage)) &&
        !memcmp(scanout,savedScreen,sizeof(scanout)));
    printf("%s format %lu lower RGBA %02x%02x%02x%02x upper RGBA %02x%02x%02x%02x\n",
        useNative ? "native" : "ordering", (ULONG)format,output[3],output[4],output[5],output[6],output[16],output[17],output[18],output[19]);
}

int main(void)
{
    struct RTG3DCaps caps = {.size=sizeof(caps)};
    state.width=4; state.height=3; state.native=(APTR)&privateSurface; state.shader.api=&recording;
    state.fence=17; allowFinish=allowTarget=TRUE;
    CHECK(ops.base.getCaps(&state,&caps)==RTG3D_OK && (caps.features & RTG3D_CAP_DRAWABLE_READBACK));
    for (unsigned native=0;native<2;++native) {
        checkFormat(RGBFB_B8G8R8A8,native);
        checkFormat(RGBFB_R8G8B8A8,native);
        checkFormat(RGBFB_R5G6B5PC,native);
    }
    state.native=(APTR)&privateSurface; state.shader.api=&recording;
    state.completed=9;
    struct RTG3DTransfer t=transfer();
    CHECK(ops.base.readback(NULL,&t)==RTG3D_INVALID);
    rejected(NULL,RTG3D_INVALID,0,0);
#define INVALID(field,value) do { t=transfer(); t.field=(value); rejected(&t,RTG3D_INVALID,0,0); } while (0)
    INVALID(size,sizeof(t)-1); INVALID(offset,1); INVALID(level,1); INVALID(width,0); INVALID(height,0);
    INVALID(x,4); INVALID(y,3); INVALID(x,~0UL); INVALID(width,4); INVALID(height,4);
    INVALID(data,NULL); INVALID(rowBytes,7); INVALID(byteCount,20); INVALID(rowBytes,~0UL);
    t=transfer(); t.rowBytes=~0UL-8; t.byteCount=~0UL; rejected(&t,RTG3D_INVALID,0,0);
    t=transfer(); t.resource=39; rejected(&t,RTG3D_INVALID,0,0);
    t=transfer(); allowFinish=FALSE; rejected(&t,RTG3D_DEVICE_LOST,1,0); allowFinish=TRUE;
    allowTarget=FALSE; rejected(&t,RTG3D_DEVICE_LOST,1,1); allowTarget=TRUE;
    privateSurface.RGBFormat=RGBFB_NONE; rejected(&t,RTG3D_UNSUPPORTED,1,1);
    privateSurface.RGBFormat=RGBFB_R8G8B8A8; privateSurface.BytesPerRow=14; rejected(&t,RTG3D_DEVICE_LOST,1,1);
    privateSurface.BytesPerRow=20; privateSurface.Memory=NULL; rejected(&t,RTG3D_DEVICE_LOST,1,1);
    state.shader.exec=*(struct ExecBase**)4;
    struct RTG3DResourceInfo b={.size=sizeof(b),.kind=RTG3D_BUFFER,.byteSize=4};
    RTG3DHandle handle=0;
    CHECK(ops.base.createResource(&state,&b,&handle)==RTG3D_OK && handle!=RTG3D_DEFAULT_DRAWABLE);
    if (handle) {
        ULONG original=0x5a19c723, copy=0;
        struct RTG3DTransfer named={.size=sizeof(named),.resource=handle,.byteCount=sizeof(copy),.data=&original};
        unsigned oldFinish=finishes;
        CHECK(ops.base.upload(&state,&named)==RTG3D_OK);
        named.data=&copy;
        CHECK(ops.base.readback(&state,&named)==RTG3D_OK && copy==original && oldFinish==finishes);
        ops.base.destroyResource(&state,handle);
    }
    printf("Intel private default-color readback: %u checks, %u errors, %u presents\n",checks,errors,scans);
    return errors ? 20 : 0;
}
