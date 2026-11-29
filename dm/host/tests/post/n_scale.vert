#version 450
layout(location = 0) in vec4 a;
void main() { gl_Position.x = a.x * 2.0; gl_Position.y = a.y; gl_Position.z = a.z; gl_Position.w = a.w; }
