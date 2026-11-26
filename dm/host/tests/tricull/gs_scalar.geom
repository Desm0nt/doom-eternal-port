#version 450
layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;
layout(location = 9) in vec4 a[]; layout(location = 9) out vec4 oa;
layout(set = 0, binding = 9, std430) buffer S0 { uint s0[]; };
void main() {
    float x, y, z, w;
    x = gl_in[0].gl_Position.x; y = gl_in[0].gl_Position.y; z = gl_in[0].gl_Position.z; w = gl_in[0].gl_Position.w;
    gl_Position.x = x; gl_Position.y = y; gl_Position.z = z; gl_Position.w = w;
    x = a[0].x; y = a[0].y; z = a[0].z; w = a[0].w; oa.x = x; oa.y = y; oa.z = z; oa.w = w; EmitVertex();
    x = gl_in[1].gl_Position.x; y = gl_in[1].gl_Position.y; z = gl_in[1].gl_Position.z; w = gl_in[1].gl_Position.w;
    gl_Position.x = x; gl_Position.y = y; gl_Position.z = z; gl_Position.w = w;
    x = a[1].x; y = a[1].y; z = a[1].z; w = a[1].w; oa.x = x; oa.y = y; oa.z = z; oa.w = w; EmitVertex();
    x = gl_in[2].gl_Position.x; y = gl_in[2].gl_Position.y; z = gl_in[2].gl_Position.z; w = gl_in[2].gl_Position.w;
    gl_Position.x = x; gl_Position.y = y; gl_Position.z = z; gl_Position.w = w;
    x = a[2].x; y = a[2].y; z = a[2].z; w = a[2].w; oa.x = x; oa.y = y; oa.z = z; oa.w = w; EmitVertex();
    EndPrimitive();
    atomicAdd(s0[0], 1u);
}
