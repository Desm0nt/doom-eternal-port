#version 450
// in the class: no gl_FragCoord at all (a constant fill)
layout(set = 0, binding = 16, std140) uniform C { vec4 c[4]; } c3;
layout(location = 0) out vec4 o;
void main() { o = c3.c[0]; }
