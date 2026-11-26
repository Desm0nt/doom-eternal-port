#version 450
layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;
layout(location = 9) in vec4 a[]; layout(location = 9) out vec4 oa;
void main() {
    if (gl_in[0].gl_Position.w < 0.0) return;
    gl_Position = gl_in[0].gl_Position; oa = a[0]; EmitVertex();
    gl_Position = gl_in[1].gl_Position; oa = a[1]; EmitVertex();
    gl_Position = gl_in[2].gl_Position; oa = a[2]; EmitVertex(); EndPrimitive();
}
