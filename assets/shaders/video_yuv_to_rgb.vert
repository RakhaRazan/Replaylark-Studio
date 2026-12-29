#version 330 core

out vec2 vTexCoord;

void main() {
    // Fullscreen triangle covering NDC [-1, 1] x [-1, 1] without a VBO.
    // Maps NDC (-1, -1) -> UV (0, 0) so FBO row 0 holds video top row
    // for right-side-up display in Dear ImGui (uv0=(0,0), uv1=(1,1)).
    vec2 pos = vec2(
        (gl_VertexID == 1) ? 3.0 : -1.0,
        (gl_VertexID == 2) ? 3.0 : -1.0
    );
    vTexCoord = 0.5 * (pos + 1.0);
    gl_Position = vec4(pos, 0.0, 1.0);
}
