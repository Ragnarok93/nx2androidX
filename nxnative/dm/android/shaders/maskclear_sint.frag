#version 450
// Typed masked clear: the attachment write mask preserves other channels.
layout(push_constant) uniform P { ivec4 c; } p;
layout(location = 0) out ivec4 o;
void main() { o = p.c; }
