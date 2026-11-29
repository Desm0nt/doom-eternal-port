#version 450
layout(location = 0) in vec4 a;
void main() { gl_Position.x = a.y; gl_Position.y = a.x; gl_Position.z = a.z; gl_Position.w = a.w; }
