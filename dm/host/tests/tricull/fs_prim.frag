#version 450
layout(location = 9) in vec4 a;
void main() { if (gl_PrimitiveID == 3 || a.x < 0.5) discard; }
