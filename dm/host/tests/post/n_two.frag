#version 450
layout(location = 0) out vec4 o;
layout(location = 1) out vec4 p;
void main() { o = vec4(gl_FragCoord.x); p = vec4(gl_FragCoord.y); }
