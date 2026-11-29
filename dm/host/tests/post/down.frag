#version 450
// [ETERNAL route B, 4.3] Fixture of etr_vkn_post_spv_test.c, in the class: a reduction step in the translator's shape (gl_FragCoord.x / .y
// through access chains, a uniform scale, explicit-LOD samples and a gather, one vec4 output, two returns).
layout(set = 0, binding = 4, std140) uniform S { float scale[4]; } s;
layout(set = 0, binding = 16, std140) uniform C { vec4 c[4]; } c3;
layout(set = 0, binding = 10) uniform sampler2D t;
layout(location = 0) out vec4 o;
void main() {
    float x = gl_FragCoord.x / s.scale[0];
    float y = gl_FragCoord.y / s.scale[0];
    precise float u = x * c3.c[0].x;
    precise float v = y * c3.c[0].y;
    vec4 g = textureGather(t, vec2(u, v));
    vec3 a = textureLod(t, vec2(u, v) + c3.c[1].xy, 0.0).xyz;
    if (g.x > 2.0) { o = vec4(a, 1.0); return; }
    o.x = min(min(g.x, g.y), min(g.z, g.w)); o.y = a.x; o.z = a.y; o.w = a.z;
}
