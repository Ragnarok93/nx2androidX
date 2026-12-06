// Canonical grid used by both the standalone EASU writer and staged reader.
// Clamp is part of the fused RCAS neighbor contract.
vec2 guestEasuGridUV(vec2 pixel, vec2 extent) {
    vec2 step = 1.0 / extent;
    return clamp(pixel / extent, step * 0.5, 1.0 - step * 0.5);
}
