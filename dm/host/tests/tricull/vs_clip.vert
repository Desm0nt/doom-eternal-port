#version 450
layout(location = 0) in vec4 p; layout(location = 9) out vec4 a;
void main() { gl_Position = p; a = p; gl_ClipDistance[0] = p.x; }
