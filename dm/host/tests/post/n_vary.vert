#version 450
layout(location = 0) in vec4 a;
layout(location = 0) out vec2 uv;
void main() { gl_Position = a; uv = a.xy; }
