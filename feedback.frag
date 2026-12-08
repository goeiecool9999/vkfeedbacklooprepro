#version 450

layout(location = 0) flat in ivec2 vShift;
layout(location = 1) flat in int vLayer;
layout(binding = 0) uniform sampler2D prevColor;
layout(location = 0) out vec4 outColor;
#ifdef MRT_CEMU
layout(location = 1) out vec4 out1;
layout(location = 3) out vec4 out3;
layout(location = 5) out vec4 out5;
#endif
#ifdef MRT
layout(location = 1) out vec4 out1;
layout(location = 2) out vec4 out2;
layout(location = 3) out vec4 out3;
#endif

// read-modify-write through the feedback loop: every covering draw adds 1.
// vShift (push constant) reads a neighbouring pixel instead of the one being written
void main() {
    ivec2 size = textureSize(prevColor, 0);
    ivec2 c = clamp(ivec2(gl_FragCoord.xy) + vShift, ivec2(0), size - 1);
#ifdef USE_TEXTURE
    vec4 prev = texture(prevColor, (vec2(c) + 0.5) / vec2(size));
#else
    vec4 prev = texelFetch(prevColor, c, 0);
#endif
#ifdef DISCARD_PX
    // after the sample, like the alpha test in the Cemu shader
    if ((int(gl_FragCoord.x) * 7 + int(gl_FragCoord.y) * 13 + vLayer * 5) % 11 == 0)
        discard;
#endif
    outColor = prev + vec4(1.0);
    // layer index as an exact 8-bit value, checked by the host
    float code = float(vLayer % 250 + 1) / 255.0;
#ifdef MRT_CEMU
    out1 = vec4(code);
    out3 = vec4(code);
    out5 = vec4(code);
#endif
#ifdef MRT
    out1 = vec4(code);
    out2 = vec4(code);
    out3 = vec4(code);
#endif
}
