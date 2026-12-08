#version 450

layout(binding = 0) uniform sampler2D prevColor;
layout(location = 0) out vec4 outColor;
#ifdef MRT
layout(location = 1) out vec4 out1;
layout(location = 2) out vec4 out2;
layout(location = 3) out vec4 out3;
#endif

// read-modify-write through the feedback loop: every covering draw adds 1
void main() {
#ifdef USE_TEXTURE
    vec4 prev = texture(prevColor, gl_FragCoord.xy / vec2(textureSize(prevColor, 0)));
#else
    vec4 prev = texelFetch(prevColor, ivec2(gl_FragCoord.xy), 0);
#endif
    outColor = prev + vec4(1.0);
#ifdef MRT
    out1 = vec4(0.25);
    out2 = vec4(0.5);
    out3 = vec4(0.75);
#endif
}
