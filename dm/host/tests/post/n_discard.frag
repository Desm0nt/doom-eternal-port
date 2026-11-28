#version 450
layout(set = 0, binding = 10) uniform sampler2D t;
layout(location = 0) out vec4 o;
void main() { o = texelFetch(t, ivec2(gl_FragCoord.x, gl_FragCoord.y), 0); if (o.w < 0.5) discard; }
