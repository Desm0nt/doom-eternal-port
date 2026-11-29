#version 450
// light-like HDR math from constant buffers: unknown range, nothing proven; wide mode marks it
layout(set = 0, binding = 0) uniform sampler2D t0;
layout(set = 0, binding = 1) uniform U { vec4 c[8]; } u;
layout(location = 0) in vec4 v0;
layout(location = 1) in vec4 v1;
layout(location = 0) out vec4 o0;
void main() {
    vec4 t = texture(t0, v0.xy);
    vec3 n = normalize(v1.xyz);
    float ndl = max(dot(n, u.c[0].xyz), 0.0);
    vec3 light = u.c[1].rgb * ndl * u.c[2].x * u.c[2].y * u.c[2].z;   // intensity * exposure * scale: unknown range (overflows fp16 in the strong HDR range)
    o0 = vec4(t.rgb * light + u.c[3].rgb, 1.0);
}
