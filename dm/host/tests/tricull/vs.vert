#version 450
layout(location = 0) in vec4 p;
layout(location = 0) out vec4 code; layout(location = 1) out vec4 scr; layout(location = 9) out vec4 a; layout(location = 16) out vec4 b;
invariant gl_Position;
void main() { gl_Position = p; code = p; scr = p; a = p * 2.0; b = p * 3.0; }
