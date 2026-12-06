#version 450
// Synthetic full-screen guest grid. No game shader or copyrighted asset needed.
layout(location = 0) noperspective out vec4 interpolated;
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    interpolated = vec4(p, 0.0, 0.0);
}
