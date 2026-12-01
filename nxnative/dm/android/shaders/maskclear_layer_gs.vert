#version 450
// Geometry fallback: pass the instance's layer to the next stage.
layout(location = 0) flat out int layer;
void main() {
    vec2 p = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1) * 4.0 - 1.0;
    gl_Position = vec4(p, 0.0, 1.0);
    layer = gl_InstanceIndex;
}
