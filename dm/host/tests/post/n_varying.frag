#version 450
layout(set = 0, binding = 10) uniform sampler2D t;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
void main() { o = textureLod(t, uv, 0.0); }
