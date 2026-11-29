#version 450
// [2.5] a use the sink refuses: the block's length
layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;
layout(std430, binding = 15) buffer S1 { uint d[]; } s1;
void main() {
    s1.d[0] = uint(s1.d.length());
    gl_Position = gl_in[0].gl_Position; EmitVertex(); gl_Position = gl_in[1].gl_Position; EmitVertex(); gl_Position = gl_in[2].gl_Position; EmitVertex(); EndPrimitive();
}
