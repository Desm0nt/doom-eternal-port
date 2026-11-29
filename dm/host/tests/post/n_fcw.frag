#version 450
layout(location = 0) out vec4 o;
void main() { vec4 f = gl_FragCoord; o = f.xyww; }
