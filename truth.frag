#version 450

layout(location = 0) out vec4 outColor;

// reference: same geometry, additive blending instead of a feedback loop
void main() {
    outColor = vec4(1.0);
}
