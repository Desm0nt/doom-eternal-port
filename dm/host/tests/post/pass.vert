#version 450
// the translator's full-target vertex stage: constants first, then the four components of the one input
layout(set = 0, binding = 0, std140) uniform S { float scale[4]; } s;
layout(location = 0) in vec4 a;
void main() {
    gl_PointSize = 1.0;
    gl_Position.x = 0.0; gl_Position.y = 0.0; gl_Position.z = 0.0; gl_Position.w = 1.0;
    float x = a.x; float y = a.y; float z = a.z; float w = a.w;
    gl_Position.x = x; gl_Position.y = y; gl_Position.z = z; gl_Position.w = w;
}
