/* SPDX-License-Identifier: MPL-2.0 */
#include <graphics/modeid.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <proto/rtg3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Library* P96Base;
struct Library* RTG3DBase;

static BOOL checkDivision(const struct RTG3DBinding* binding)
{
    static const char vertex[] =
        "#version 300 es\n"
        "layout(location=0) in vec2 position;\n"
        "layout(location=1) in float packedColor;\n"
        "out highp vec4 normalized;\n"
        "void main() {\n"
        "    gl_Position=vec4(position,0.0,1.0);\n"
        "    uint rgba=floatBitsToUint(packedColor);\n"
        "    normalized=vec4(uvec4(rgba,rgba>>8u,rgba>>16u,rgba>>24u)&255u)/255.0;\n"
        "}\n";
    static const char fragment[] =
        "#version 300 es\n"
        "precision highp float; in vec4 normalized; out vec4 pixel;\n"
        "void main() { pixel=normalized; }\n";
    const struct RTG3DShaderSource sources[] = {
        {RTG3D_VERTEX_SHADER, sizeof(vertex) - 1, vertex},
        {RTG3D_FRAGMENT_SHADER, sizeof(fragment) - 1, fragment}
    };
    const struct RTG3DProgramInfo shaders = {
        .size = sizeof(shaders), .sourceCount = 2, .sources = sources, .glslVersion = 300
    };
    static const struct {
        float position[2];
        ULONG color;
    } vertices[] = {
        {{-1, -1}, 0xff7f0100}, {{3, -1}, 0xff7f0100}, {{-1, 3}, 0xff7f0100}
    };
    const struct RTG3DResourceInfo info = {
        .size = sizeof(info), .kind = RTG3D_BUFFER, .byteSize = sizeof(vertices)
    };
    const struct RTG3DOperations* ops = binding->operations;
    APTR context = binding->context;
    RTG3DHandle program = 0, buffer = 0;
    BOOL passed = FALSE;

    if (ops->createProgram(context, &shaders, &program) != RTG3D_OK) {
        puts("Could not compile the division shader.");
        return FALSE;
    }

    if (ops->createResource(context, &info, &buffer) == RTG3D_OK) {
        const struct RTG3DTransfer upload = {
            .size = sizeof(upload), .resource = buffer, .byteCount = sizeof(vertices), .data = (APTR)vertices
        };
        const struct RTG3DVertexAttrib attributes[] = {
            {.buffer = buffer, .location = 0, .stride = sizeof(vertices[0]), .components = 2, .type = 0x1406},
            {.buffer = buffer, .location = 1, .offset = 2 * sizeof(float), .stride = sizeof(vertices[0]),
                .components = 1, .type = 0x1406}
        };
        const struct RTG3DBindings inputs = {
            .size = sizeof(inputs), .attribCount = 2, .attribs = attributes
        };
        const struct RTG3DRasterState raster = {
            .size = sizeof(raster), .viewport = {0, 0, 8, 8}, .depthFar = 1, .frontFace = 0x0901,
            .colorWriteMask = 15
        };
        const struct RTG3DCommand draw = {.size = sizeof(draw), .kind = RTG3D_DRAW,
            .data.draw = {.program = program, .bindings = &inputs, .raster = &raster,
                .primitive = 4, .count = 3, .instanceCount = 1}};
        static const UBYTE expected[] = {0, 1, 127, 255};
        UBYTE rgba[4] = {0};
        const struct RTG3DTransfer read = {.size = sizeof(read), .x = 2, .y = 3, .width = 1,
            .height = 1, .rowBytes = sizeof(rgba), .byteCount = sizeof(rgba), .data = rgba};
        RTG3DFence fence = 0;

        if (ops->upload(context, &upload) == RTG3D_OK &&
            ops->submit(context, &draw, 1, &fence) == RTG3D_OK && fence &&
            ops->readback(context, &read) == RTG3D_OK) {
            printf("Vertex division RGBA %u,%u,%u,%u (expected 0,1,127,255).\n",
                rgba[0], rgba[1], rgba[2], rgba[3]);
            passed = memcmp(rgba, expected, sizeof(rgba)) == 0;
        }
        ops->destroyResource(context, buffer);
    }

    ops->destroyProgram(context, program);
    return passed;
}

int main(int argc, char** argv)
{
    if (argc != 2) {
        puts("Usage: IntelShaderDivisionTest <32-bit Picasso96 mode ID in hexadecimal>");
        return 20;
    }

    char* end;
    ULONG mode = strtoul(argv[1], &end, 16);
    if (end == argv[1] || *end || mode == (ULONG)INVALID_ID) {
        return 20;
    }

    BOOL passed = FALSE;
    P96Base = OpenLibrary("Picasso96API.library", 2);
    RTG3DBase = OpenLibrary("rtg3d.library", 1);

    if (P96Base && RTG3DBase && p96GetModeIDAttr(mode, P96IDA_ISP96) &&
        p96GetModeIDAttr(mode, P96IDA_DEPTH) == 32) {
        struct Screen* screen = OpenScreenTags(NULL, SA_DisplayID, mode, SA_Depth, 32,
            SA_Quiet, TRUE, SA_ShowTitle, FALSE, TAG_DONE);
        if (screen) {
            const struct RTG3DOpenInfo open = {.size = sizeof(open), .abiVersion = RTG3D_ABI_VERSION,
                .bitmap = screen->RastPort.BitMap, .modeID = mode, .drawableWidth = 8, .drawableHeight = 8};
            struct RTG3DBinding binding = {.size = sizeof(binding), .abiVersion = RTG3D_ABI_VERSION};

            if (RTG3DOpen(&open, &binding) == RTG3D_OK) {
                passed = checkDivision(&binding);
                RTG3DClose(&binding);
            }
            CloseScreen(screen);
        }
    }

    if (RTG3DBase) {
        CloseLibrary(RTG3DBase);
    }
    if (P96Base) {
        CloseLibrary(P96Base);
    }
    return passed ? 0 : 20;
}
