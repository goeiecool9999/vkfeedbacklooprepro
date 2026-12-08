#version 450

layout(binding = 0) uniform sampler2D prevColor;
layout(location = 0) out vec4 outColor;

// read-modify-write through the feedback loop: every covering draw adds 1
void main() {
    outColor = texelFetch(prevColor, ivec2(gl_FragCoord.xy), 0) + vec4(1.0);
}
