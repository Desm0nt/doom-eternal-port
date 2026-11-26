#version 450
layout(location = 5) in vec4 a;
void main() { if (a.x < 0.5) discard; }
