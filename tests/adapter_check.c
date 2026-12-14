/* SPDX-License-Identifier: MPL-2.0 */
#include "src/rtg3d_trial.c"
#include "src/intel_draw.h"
#include <stdio.h>
#include <string.h>
struct Intel3DContext* adapterContext(struct ExecBase*);
unsigned long adapterMetric(unsigned n);
unsigned fixtureWord(unsigned heap,unsigned offset);
void retireRecorded(void);
int checkCardTexture(void);
int checkTexturePressure(void);
int checkDirectVertices(void);
int checkVertexDma(void);
int checkResidentKernels(void);
const char rom_end = 0;
static unsigned waits;
static BOOL failFinish(struct Intel3DContext* native)
{
    (void)native;
    ++waits;
    return FALSE;
}
enum {WIDTH=16,HEIGHT=12};
static LONG readPixels(const struct RTG3DBinding* binding, RTG3DHandle resource,
    ULONG x, ULONG y, UBYTE color[4])
{
    const struct RTG3DTransfer transfer = {.size = sizeof(transfer), .resource = resource,
        .x = x, .y = y, .width = 1, .height = 1, .rowBytes = 4, .byteCount = 4, .data = color};
    return binding->operations->readback(binding->context, &transfer);
}

static BOOL matches(const struct RTG3DBinding* binding, RTG3DHandle resource,
    ULONG x, ULONG y, const UBYTE expected[4])
{
    UBYTE pixel[4] = {0, 0, 0, 0};
    LONG status = readPixels(binding, resource, x, y, pixel);
    printf("Image %lu pixel %lu,%lu status %ld RGBA %u,%u,%u,%u\n",
        resource, x, y, status, pixel[0], pixel[1], pixel[2], pixel[3]);
    return status == RTG3D_OK && !memcmp(pixel, expected, 4);
}

static LONG findSampler(const struct RTG3DBinding* binding, RTG3DHandle program)
{
    struct RTG3DReflection result = {.size = sizeof(result)};
    char name[16];
    LONG status = binding->operations->reflect(binding->context, program, RTG3D_UNIFORM, 0,
        name, sizeof(name), &result);
    return status == RTG3D_OK && !strcmp(name, "tex") ? result.location : -1;
}

static int checkTarget(const struct RTG3DBinding* binding)
{
    const struct RTG3DOperations* ops = binding->operations;
    APTR context = binding->context;
    const struct RTG3DResourceInfo imageInfo = {.size = sizeof(imageInfo), .kind = RTG3D_IMAGE,
        .width = WIDTH, .height = HEIGHT, .levels = 1, .format = 0x8058}; // GL_RGBA8
    RTG3DHandle image = 0;
    LONG status = ops->createResource(context, &imageInfo, &image);
    if (status != RTG3D_OK) {
        printf("RGBA8 image creation failed (%ld).\n", status);
        return 20;
    }

    UBYTE rgba[WIDTH * HEIGHT * 4];
    const UBYTE bottom[] = {0, 0, 255, 79};
    const UBYTE top[] = {255, 255, 0, 113};
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < WIDTH; ++x) {
            memcpy(rgba + (y * WIDTH + x) * 4, y < HEIGHT / 2 ? bottom : top, 4);
        }
    }

    const struct RTG3DTransfer upload = {.size = sizeof(upload), .resource = image,
        .width = WIDTH, .height = HEIGHT, .rowBytes = WIDTH * 4, .byteCount = sizeof(rgba), .data = rgba};
    status = ops->upload(context, &upload);
    if (status != RTG3D_OK) {
        printf("RGBA8 upload failed (%ld).\n", status);
        return 20;
    }

    static const char vertex[] =
        "#version 300 es\nlayout(location=0) in vec2 pos;\nout vec2 uv;\n"
        "void main() { gl_Position = vec4(pos, 0.0, 1.0); uv = pos * 0.5 + 0.5; }\n";
    static const char fragment[] =
        "#version 300 es\nprecision mediump float;\nuniform sampler2D tex;\nin vec2 uv;\nout vec4 color;\n"
        "void main() { vec4 value = texture(tex, uv); color = vec4(value.rgb, value.a); }\n";
    const struct RTG3DShaderSource sources[] = {
        {RTG3D_VERTEX_SHADER, sizeof(vertex) - 1, vertex},
        {RTG3D_FRAGMENT_SHADER, sizeof(fragment) - 1, fragment},
    };
    const struct RTG3DAttribBinding attributes = {"pos", 0};
    const struct RTG3DProgramInfo programInfo = {.size = sizeof(programInfo), .sourceCount = 2,
        .sources = sources, .glslVersion = 300, .attribBindingCount = 1, .attribBindings = &attributes};
    RTG3DHandle program;
    status = ops->createProgram(context, &programInfo, &program);
    if (status != RTG3D_OK) {
        printf("Texture shader link failed (%ld).\n", status);
        return 20;
    }

    LONG samplerLocation = findSampler(binding, program);
    if (samplerLocation < 0) {
        puts("Missing linked sampler.");
        return 20;
    }

    static const FLOAT vertices[][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    const struct RTG3DResourceInfo vertexInfo = {.size = sizeof(vertexInfo), .kind = RTG3D_BUFFER,
        .byteSize = sizeof(vertices)};
    RTG3DHandle buffer;
    status = ops->createResource(context, &vertexInfo, &buffer);
    if (status != RTG3D_OK) {
        printf("Vertex buffer allocation failed (%ld).\n", status);
        return 20;
    }

    const struct RTG3DTransfer vertexUpload = {.size = sizeof(vertexUpload), .resource = buffer,
        .byteCount = sizeof(vertices), .data = (APTR)vertices};
    status = ops->upload(context, &vertexUpload);
    if (status != RTG3D_OK) {
        printf("Vertex buffer upload failed (%ld).\n", status);
        return 20;
    }

    const struct RTG3DTarget target = {.colors = &image, .colorCount = 1};
    const struct RTG3DVertexAttrib attribute = {.buffer = buffer, .location = 0,
        .stride = sizeof(vertices[0]), .components = 2, .type = 0x1406}; // GL_FLOAT
    const ULONG unit = 0;
    const struct RTG3DUniform uniform = {.location = samplerLocation, .elements = 1,
        .byteCount = sizeof(unit), .values = &unit};
    const struct RTG3DTextureBinding texture = {.image = image, .unit = unit,
        .minFilter = 0x2600, .magFilter = 0x2600, .wrapS = 0x812f, .wrapT = 0x812f};
    const struct RTG3DBindings inputs = {.size = sizeof(inputs), .attribCount = 1, .attribs = &attribute,
        .uniformCount = 1, .uniforms = &uniform, .textureCount = 1, .textures = &texture};
    const struct RTG3DRasterState raster = {.size = sizeof(raster), .viewport = {0, 0, WIDTH, HEIGHT},
        .depthFar = 1, .frontFace = 0x0901, .colorWriteMask = 15};
    struct RTG3DCommand draw = {.size = sizeof(draw), .kind = RTG3D_DRAW,
        .data.draw = {.target = &target, .program = program, .bindings = &inputs, .raster = &raster,
            .primitive = 4, .count = 3, .instanceCount = 1}}; // GL_TRIANGLES
    RTG3DFence fence = 0;
    status = ops->submit(context, &draw, 1, &fence);
    if ((status != RTG3D_INVALID && status != RTG3D_UNSUPPORTED) || fence) {
        printf("Active image feedback submitted (%ld, fence %lu).\n", status, fence);
        return 20;
    }

    if (!matches(binding,image,8,2,bottom) || !matches(binding,image,9,10,top) ||
        adapterMetric(0)!=1 || adapterMetric(2)!=0 || adapterMetric(3)!=0) return 20;
    struct RTG3DCaps caps = {.size = sizeof(caps)};
    if (ops->getCaps(context, &caps) != RTG3D_OK || !(caps.features & RTG3D_CAP_IMAGE_TARGET) ||
        caps.maxColorAttachments != 1 || caps.maxImageWidth != 4096 || caps.maxImageHeight != 4096) return 20;

    /* Simulate an incomplete completion boundary and verify that a failed
     * CPU subimage transfer leaves both rows, their neighbors and padding intact. */
    UBYTE patch[] = {71,72,73,74, 81,82,83,84, 0xee,0xee,0xee, 91,92,93,94, 101,102,103,104};
    UBYTE original[sizeof(patch)];
    memcpy(original,patch,sizeof(patch));
    struct RTG3DTransfer sub={.size=sizeof(sub),.resource=image,.level=0,.x=8,.y=4,.width=2,.height=2,
        .rowBytes=11,.byteCount=sizeof(patch),.data=patch};
    struct Intel3DInterface blocked = intel3DInterface;
    blocked.finish=failFinish;
    struct TrialContext* state=context;
    state->shader.api=&blocked;
    if(ops->upload(context,&sub)!=RTG3D_BUSY || waits!=1) return 20;
    state->shader.api=&intel3DInterface;
    if(!matches(binding,image,8,4,bottom) || !matches(binding,image,9,5,bottom)) return 20;
    if(ops->upload(context,&sub)!=RTG3D_OK || memcmp(patch,original,sizeof(patch))) return 20;
    if(!matches(binding,image,8,4,patch) || !matches(binding,image,9,4,patch+4) ||
       !matches(binding,image,8,5,patch+11) || !matches(binding,image,9,5,patch+15) ||
       !matches(binding,image,7,4,bottom) || !matches(binding,image,10,5,bottom) ||
       !matches(binding,image,8,3,bottom) || !matches(binding,image,9,6,top) || adapterMetric(0)!=1) return 20;
    printf("Canonical feature %08lx with one color attachment and 4096x4096 image limit; partial upload preserves 2 rows and 4 neighbors.\n",caps.features);
    UBYTE guarded[16];
    memset(guarded,0xa7,sizeof(guarded));
    struct RTG3DTransfer bad={.size=sizeof(bad),.resource=image,.level=0,.x=15,.y=2,.width=2,.height=1,
        .rowBytes=8,.byteCount=8,.data=guarded+2};
    if(ops->readback(context,&bad)!=RTG3D_INVALID) return 20;
    bad.x=4; bad.height=2; bad.byteCount=15;
    if(ops->readback(context,&bad)!=RTG3D_INVALID) return 20;
    for(unsigned i=0;i<sizeof(guarded);++i) if(guarded[i]!=0xa7) return 20;

    struct RTG3DTarget invalid=target;
    struct RTG3DCommand tryClear={.size=sizeof(tryClear),.kind=RTG3D_CLEAR,
        .data.clear={.target=&invalid,.rect={1,1,1,1},.mask=0x4000,.colorWriteMask=15}};
    invalid.colorCount=2;
    if(ops->submit(context,&tryClear,1,&fence)!=RTG3D_UNSUPPORTED || fence) return 20;
    invalid.colorCount=1; invalid.depthStencil=image;
    if(ops->submit(context,&tryClear,1,&fence)!=RTG3D_UNSUPPORTED || fence) return 20;
    invalid.depthStencil=0; invalid.colors=&buffer;
    if(ops->submit(context,&tryClear,1,&fence)!=RTG3D_INVALID || fence) return 20;
    if(adapterMetric(3) || adapterMetric(0)!=1) return 20;
    const struct RTG3DCommand clear = {.size = sizeof(clear), .kind = RTG3D_CLEAR,
        .data.clear = {.target = &target, .rect = {4, 6, 8, 3}, .mask = 0x4000,
            .color = {1, 0, 0.5f, 1}, .colorWriteMask = 15}};
    status = ops->submit(context, &clear, 1, &fence);
    if (status != RTG3D_OK || !fence) {
        printf("Named image clear failed (%ld).\n", status);
        return 20;
    }

    draw.data.draw.target = NULL;
    fence = 0;
    status = ops->submit(context, &draw, 1, &fence);
    if (status != RTG3D_OK || !fence) {
        printf("Sampling a rendered image failed (%ld).\n", status);
        return 20;
    }


    /* Inspect actual emitted bytes; FS-UAE has no Intel GPU or EU execution. */
    ULONG namedAddress = fixtureWord(0,4096+32);
    if (!namedAddress || fixtureWord(0,8192+96)!=(6U<<16|4) ||
        fixtureWord(0,8192+100)!=(8U<<16|11) || fixtureWord(1,4096+128+32)!=namedAddress ||
        fixtureWord(1,4096+32)==namedAddress || adapterMetric(2)) return 20;
    printf("Queued upper-row clear and sample; shared VA %08lx; GL scissor %08lx %08lx.\n",namedAddress,
        (ULONG)fixtureWord(0,8192+96),(ULONG)fixtureWord(0,8192+100));

    RTG3DHandle second;
    if (ops->createResource(context,&imageInfo,&second)!=RTG3D_OK) return 20;
    const struct RTG3DTarget secondTarget={.colors=&second,.colorCount=1};
    draw.data.draw.target=&secondTarget;
    struct RTG3DRasterState upper=raster;
    upper.flags=RTG3D_RASTER_SCISSOR|RTG3D_RASTER_CULL;
    upper.scissor=(struct RTG3DRect){3,8,7,2};
    upper.cullFace=0x0405;
    draw.data.draw.raster=&upper;
    if(ops->submit(context,&draw,1,&fence)!=RTG3D_OK || !fence) return 20;
    if (fixtureWord(2,8192+96)!=(8U<<16|3) || fixtureWord(2,8192+100)!=(9U<<16|9) ||
        fixtureWord(2,4096+128+32)!=namedAddress || fixtureWord(2,4096+32)==namedAddress ||
        fixtureWord(2,8192+4)>>31) return 20;
    printf("Named shaded destination %08lx reads %08lx with scissor %08lx %08lx.\n",
        (ULONG)fixtureWord(2,4096+32),namedAddress,(ULONG)fixtureWord(2,8192+96),(ULONG)fixtureWord(2,8192+100));

    if (!(caps.features & RTG3D_CAP_DEPTH_BIAS)) {
        return 20;
    }

    upper.flags |= RTG3D_RASTER_DEPTH_BIAS;
    fence = 0;
    if (ops->submit(context, &draw, 1, &fence) != RTG3D_INVALID || fence) {
        return 20;
    }

    struct RTG3DDepthBiasRaster bias = {.raster = upper, .factor = 1.5f, .units = __builtin_nanf("")};
    bias.raster.size = sizeof(bias);
    draw.data.draw.raster = &bias.raster;
    if (ops->submit(context, &draw, 1, &fence) != RTG3D_INVALID || fence) {
        return 20;
    }

    bias.units = -1.0f;
    if (ops->submit(context, &draw, 1, &fence) != RTG3D_OK || !fence) {
        return 20;
    }

    retireRecorded();
    unsigned long first_ticket = adapterMetric(3);

    for (unsigned i = 0; i < INTEL_RENDER_DRAW_HEAPS; ++i) {
        fence = 0;
        if (ops->submit(context, &draw, 1, &fence) != RTG3D_OK || !fence) {
            return 20;
        }
    }

    fence = 0;
    if (adapterMetric(3) - first_ticket != INTEL_RENDER_STREAMS ||
        ops->submit(context, &draw, 1, &fence) != RTG3D_BUSY || fence) {
        return 20;
    }
    printf("%u draws held in %u command streams before backpressure.\n",
        INTEL_RENDER_DRAW_HEAPS, INTEL_RENDER_STREAMS);

    ops->destroyResource(context,image);
    ops->destroyResource(context,second);
    ops->destroyResource(context,buffer);
    ops->destroyProgram(context,program);
    if (adapterMetric(1)!=0 || adapterMetric(2)!=0) return 20;
    retireRecorded();
    if (adapterMetric(1)!=2 || adapterMetric(2)!=0) return 20;
    puts("PASS Intel RTG3D adapter real typed ES3 shader, P96 allocation, upload/read orientation, clear/shaded bindings and retirement. Command recording only.");
    return 0;
}

static int checkTinyTarget(const struct RTG3DBinding* binding)
{
    const struct RTG3DOperations* ops = binding->operations;
    APTR context = binding->context;
    const struct RTG3DResourceInfo info = {
        .size = sizeof(info), .kind = RTG3D_IMAGE, .levels = 1, .format = 0x8058, .width = 3, .height = 2
    };
    RTG3DHandle handle = 0;
    LONG rc = ops->createResource(context, &info, &handle);
    printf("3x2 RGBA8 allocation %ld handle %lu\n", rc, handle);
    if (rc != RTG3D_OK) return 20;

    UBYTE pixels[3 * 2 * 4] = {0};
    const struct RTG3DTransfer transfer = {
        .size = sizeof(transfer), .resource = handle, .width = 3, .height = 2,
        .rowBytes = 12, .byteCount = sizeof(pixels), .data = pixels
    };
    rc = ops->upload(context, &transfer);
    printf("3x2 RGBA8 upload %ld\n", rc);
    if (rc != RTG3D_OK) return 20;

    const struct RTG3DTarget target = {.colors = &handle, .colorCount = 1};
    const struct RTG3DCommand command = {
        .size = sizeof(command), .kind = RTG3D_CLEAR,
        .data.clear = {.target = &target, .rect = {0, 0, 3, 2}, .mask = 0x4000,
            .color = {1, 0, 1, 1}, .depth = 1, .stencilWriteMask = ~0UL, .colorWriteMask = 15}
    };
    RTG3DFence fence = 0;
    rc = ops->submit(context, &command, 1, &fence);
    ULONG min = fixtureWord(0, 8192 + 96);
    ULONG max = fixtureWord(0, 8192 + 100);
    printf("3x2 named color-only clear %ld fence %lu scissor %08lx,%08lx\n", rc, fence, min, max);
    ops->destroyResource(context, handle);
    retireRecorded();
    return rc == RTG3D_OK && fence && !min && max == 0x10002 ? 0 : 20;
}

static int checkUniformLocations(void)
{
    // Attribute and uniform locations have separate namespaces. Location 6
    // is in two reflected ranges and must use the first matching record.
    const ULONG symbols[][7] = {
        {INTEL_PROGRAM_ATTRIBUTE, 0, 0x1406, 1, 0, 0, UINT32_MAX},
        {INTEL_PROGRAM_UNIFORM, 0, 0x1406, 3, 4, 0, UINT32_MAX},
        {INTEL_PROGRAM_UNIFORM, 0, 0x1406, 2, 0, UINT32_MAX, 0},
        {INTEL_PROGRAM_UNIFORM, 0, 0x1406, 2, 6, UINT32_MAX, 32},
    };
    UBYTE records[4][INTEL_PROGRAM_SYMBOL_BYTES];
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < 7; ++j) {
            intelProgramWrite32(&records[i][4 * j], symbols[i][j]);
        }
    }

    const struct IntelProgramReflection reflection = {.records = records[0], .names = "v", .count = 4};
    const struct IntelLinkedColor layout = {.uniform_words = {12, 16}};
    const ULONG values[] = {101, 102, 103, 104, 105, 106};
    const LONG locations[] = {0, 4, 6, 7, 5, 0};
    struct RTG3DUniform uniforms[6];

    for (unsigned i = 0; i < 6; ++i) {
        uniforms[i] = (struct RTG3DUniform){.location = locations[i], .elements = 1,
            .byteCount = sizeof(values[i]), .values = &values[i]};
    }
    const struct RTG3DBindings bindings = {.uniforms = uniforms, .uniformCount = 6};
    ULONG vs[12], ps[16];
    ULONG* stage[] = {vs, ps};
    const ULONG expected_vs[12] = {[0] = 102, [4] = 105, [8] = 103};
    const ULONG expected_ps[16] = {[0] = 106, [12] = 104};

    if (packIntelDrawUniforms(&reflection, &layout, &bindings, stage) != RTG3D_OK ||
        memcmp(vs, expected_vs, sizeof(vs)) || memcmp(ps, expected_ps, sizeof(ps))) {
        return 20;
    }

    uniforms[5].location = 3;
    return packIntelDrawUniforms(&reflection, &layout, &bindings, stage) == RTG3D_INVALID ? 0 : 20;
}

int main(int argc, char** argv)
{
    if (argc == 2 && !strcmp(argv[1], "UNIFORMLOCATIONS")) {
        return checkUniformLocations();
    }
    struct ExecBase* SysBase=*(struct ExecBase**)4;
    struct TrialContext trial={0};
    trial.native=adapterContext(SysBase);
    if (!trial.native) return 20;
    if (argc == 2 && !strcmp(argv[1], "CARDTEXTURE")) {
        int result = checkCardTexture();
        if (!result) {
            puts("Board-owned mip upload and deferred release passed.");
        }
        return result;
    }
    if (argc == 2 && !strcmp(argv[1], "TEXTUREPRESSURE")) {
        int result = checkTexturePressure();
        if (!result) {
            puts("Live images keep their contents when the texel arena fills.");
        }
        return result;
    }
    if (argc == 2 && !strcmp(argv[1], "DIRECTVERTICES")) {
        int result = checkDirectVertices();
        if (!result) {
            puts("Direct vertices preserve normalized values, base vertex, and GPU index order.");
        }
        return result;
    }
    if (argc == 2 && !strcmp(argv[1], "VERTEXDMA")) {
        int result = checkVertexDma();
        if (!result) {
            puts("DMA vertex pages and resident shaders preserve exact indexed data through retirement.");
        }
        return result;
    }

    if (argc == 2 && !strcmp(argv[1], "RESIDENTKERNELS")) {
        int result = checkResidentKernels();
        if (!result) {
            puts("Draws use resident kernel offsets and leave the staging page untouched.");
        }
        return result;
    }
    trial.width=trial.height=16;
    trial.shader=(struct RTGShaderContext){.exec=SysBase,.native=trial.native,.api=&intel3DInterface,.width=WIDTH,.height=HEIGHT};
    const struct RTG3DBinding bind={.operations=&ops.base,.context=&trial};
    int result = argc == 2 && !strcmp(argv[1], "TINY") ? checkTinyTarget(&bind) : checkTarget(&bind);
    return result;
}
