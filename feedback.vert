#version 450

layout(push_constant) uniform PushConstants {
    vec2 offset;
    float scale;
} pc;

// Triangle strip quad: Bottom-Left, Bottom-Right, Top-Left, Top-Right
const vec2 POSITIONS[4] = vec2[](
    vec2(-0.5, -0.5),
    vec2( 0.5, -0.5),
    vec2(-0.5,  0.5),
    vec2( 0.5,  0.5)
);

void main() {
    gl_Position = vec4(POSITIONS[gl_VertexIndex] * pc.scale + pc.offset, 0.0, 1.0);
}
