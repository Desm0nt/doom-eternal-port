#version 450
layout(location = 0) out vec4 o;
void main() { o = vec4(gl_FragCoord.x, gl_FragCoord.y, gl_FragCoord.z, 1.0); }
