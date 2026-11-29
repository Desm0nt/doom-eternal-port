#version 450
// a bounded colour chain (saturate / constants): proven marks; the UV and the alpha test stay fp32
layout(set = 0, binding = 0) uniform sampler2D t0;
layout(set = 0, binding = 1) uniform U { vec4 c[4]; } u;
layout(location = 0) in vec4 v0;
layout(location = 0) out vec4 o0;
void main() {
    vec2 uv = v0.xy * u.c[0].xy + u.c[0].zw;          // UV: precise (coordinates)
    vec4 t = texture(t0, uv);
    float a = clamp(t.w * u.c[1].x, 0.0, 1.0);
    if (a < 0.5) discard;                              // alpha test: precise (comparison)
    float r = clamp(t.x, 0.0, 1.0), g = clamp(t.y, 0.0, 1.0), b = clamp(t.z, 0.0, 1.0);
    float l = r * 0.25 + g * 0.5 + b * 0.25;           // bounded: [0, 1]
    vec3 c = mix(vec3(l), vec3(r, g, b), 0.75) * 0.9 + 0.05;
    o0 = vec4(c, a);
}
