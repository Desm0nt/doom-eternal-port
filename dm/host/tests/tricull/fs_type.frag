#version 450
layout(location = 9) in vec2 a;
void main() { if (a.x < 0.5) discard; }
