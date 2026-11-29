#version 450
layout(set = 0, binding = 0, std140) uniform S { float scale[4]; } s;
layout(location = 0) in vec4 a;
void main() { gl_Position = a; if (s.scale[0] > 1.0) gl_Position.x = 0.0; }
