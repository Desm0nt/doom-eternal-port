#version 450
// writes FragDepth: the module is left whole
layout(location = 0) in vec4 v0;
layout(location = 0) out vec4 o0;
void main() { float c = clamp(v0.x, 0.0, 1.0) * 0.5; gl_FragDepth = c; o0 = vec4(c * 0.5, c * 0.25, 0.0, 1.0); }
