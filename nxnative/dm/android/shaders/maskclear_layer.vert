#version 450
#extension GL_ARB_shader_viewport_layer_array : require
// Vulkan 1.2 shaderOutputLayer: one triangle per instance / attachment layer.
void main() {
    vec2 p = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1) * 4.0 - 1.0;
    gl_Position = vec4(p, 0.0, 1.0);
    gl_Layer = gl_InstanceIndex;
}
