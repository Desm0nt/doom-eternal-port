#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.h"
layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;
layout(location = 9) in vec4 a[]; layout(location = 16) in vec4 b[]; layout(location = 0) in vec4 code[];
layout(location = 9) out vec4 oa; layout(location = 16) out vec4 ob;
layout(set = 0, binding = 9, std430) buffer S0 { uint s0[]; };
layout(set = 0, binding = 21) uniform C4 { vec4 c4[4]; };
void main() {
    if (floatBitsToInt(c4[0].y) == 0) { EMITV(0) EMITV(1) EMITV(2) EndPrimitive(); return; }
    int o = floatBitsToInt(code[0].x) & floatBitsToInt(code[1].x) & floatBitsToInt(code[2].x);
    if ((o & 127) != 0) { EMITV(0) EMITV(1) EMITV(2) EndPrimitive(); return; }
    atomicAdd(s0[floatBitsToInt(c4[0].y) & 0x3fff], 3u);
    EMITV(0) EMITV(1) EMITV(2) EndPrimitive();
}
