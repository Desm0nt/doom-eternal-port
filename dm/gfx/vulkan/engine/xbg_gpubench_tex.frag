#version 450
// [ETERNAL gpucost] DM_GFX_GPUBENCH fragment shader of the texture cases: four combined image samplers of set 0
layout(set = 0, binding = 1) uniform sampler2D t0;
layout(set = 0, binding = 2) uniform sampler2D t1;
layout(set = 0, binding = 3) uniform sampler2D t2;
layout(set = 0, binding = 4) uniform sampler2D t3;
layout(location = 0) out vec4 c;
void main() {
    vec2 uv = gl_FragCoord.xy * (1.0 / 64.0);
    c = texture(t0, uv) + texture(t1, uv * 1.5) + texture(t2, uv * 2.0) + texture(t3, uv * 0.5);
}
