#version 450
// a vertex stage: never touched (position, invariance)
layout(location = 0) in vec4 p;
layout(location = 0) out vec4 c;
void main() { gl_Position = p * 0.5; c = clamp(p, 0.0, 1.0) * 0.5; }
