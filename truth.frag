#version 450

layout(location = 1) flat in int vLayer;
layout(location = 0) out vec4 outColor;

// reference: same geometry, additive blending instead of a feedback loop
void main() {
#ifdef DISCARD_PX
    if ((int(gl_FragCoord.x) * 7 + int(gl_FragCoord.y) * 13 + vLayer * 5) % 11 == 0)
        discard;
#endif
    outColor = vec4(1.0);
}
