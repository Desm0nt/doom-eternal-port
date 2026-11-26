#version 450
layout(location = 9) in vec4 a; layout(binding = 2) uniform sampler2D t;
void main() { if (texture(t, a.xy).a < 0.5) discard; }
