#version 450
layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;
layout(location = 9) in vec4 a[]; layout(location = 9) out vec4 oa;
void main() { for (int i = 0; i < 3; i++) { gl_Position = gl_in[i].gl_Position; oa = a[i]; EmitVertex(); } EndPrimitive(); }
