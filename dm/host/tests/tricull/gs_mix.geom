#version 450
layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;
layout(location = 9) in vec4 a[]; layout(location = 16) in vec4 b[]; layout(location = 9) out vec4 oa;
void main() {
    gl_Position = gl_in[0].gl_Position; oa = b[0]; EmitVertex();
    gl_Position = gl_in[1].gl_Position; oa = b[1]; EmitVertex();
    gl_Position = gl_in[2].gl_Position; oa = b[2]; EmitVertex(); EndPrimitive();
}
