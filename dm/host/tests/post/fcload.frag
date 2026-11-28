#version 450
// refused (shy): gl_FragCoord copied whole into a variable - where its .z / .w go is not followed
layout(set = 0, binding = 10) uniform sampler2D t;
layout(location = 0) out vec4 o;
void main() { vec4 f = gl_FragCoord; o = texelFetch(t, ivec2(f.x, f.y), 0); }
