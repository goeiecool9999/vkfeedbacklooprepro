#version 450

layout(location = 0) out vec2 fragTexCoord;

// Hardcoded triangle strip coordinates for a full-screen quad in NDC [-1, 1]
// Order: Bottom-Left, Top-Left, Bottom-Right, Top-Right
const vec2 POSITIONS[4] = vec2[](
    vec2(-1.0,  1.0), // Top-Left
    vec2(-1.0, -1.0), // Bottom-Left
    vec2( 1.0,  1.0), // Top-Right
    vec2( 1.0, -1.0)  // Bottom-Right
);

const vec2 TEX_COORDS[4] = vec2[](
    vec2(0.0, 0.0), // Top-Left UV
    vec2(0.0, 1.0), // Bottom-Left UV
    vec2(1.0, 0.0), // Top-Right UV
    vec2(1.0, 1.0)  // Bottom-Right UV
);

void main() {
    gl_Position = vec4(POSITIONS[gl_VertexIndex], 0.0, 1.0);
    fragTexCoord = TEX_COORDS[gl_VertexIndex];
}
