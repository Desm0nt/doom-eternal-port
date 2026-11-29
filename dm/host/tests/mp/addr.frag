#version 450
// an address from float math (float -> int -> index) and a loop accumulator: precise / unbounded
layout(set = 0, binding = 1) uniform U { vec4 c[16]; } u;
layout(location = 0) in vec4 v0;
layout(location = 0) out vec4 o0;
void main() {
    float f = clamp(v0.x, 0.0, 1.0) * 15.0 + 0.5;    // index math: precise (address)
    int i = int(f);
    vec4 k = u.c[i];
    float s = 0.0;
    for (int j = 0; j < 4; j++) s += clamp(u.c[j].x, 0.0, 1.0);   // loop-carried: widened
    o0 = vec4(clamp(k.x, 0.0, 1.0) * 0.5, s * 0.25, 0.0, 1.0);
}
