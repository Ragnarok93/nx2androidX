#pragma once
#include <stddef.h>
#include <stdint.h>

// The private maskclear fragment shader has exactly one Output variable and
// a direct Location 0 decoration. Relocate only that output; reject an
// unexpected shader shape or truncated instruction before changing any word.
static inline int vk_maskclear_relocate(uint32_t *words, size_t n, unsigned slot) {
    if (!words || n < 5 || words[0] != 0x07230203u || slot >= 8) return 0;
    uint32_t output = 0;
    for (size_t i = 5; i < n;) {
        unsigned wc = words[i] >> 16, op = words[i] & 0xffffu;
        if (!wc || wc > n - i) return 0;
        if (op == 59) { // OpVariable, StorageClass Output = 3
            if (wc < 4) return 0;
            if (words[i+3] == 3) {
                if (output || !words[i+2] || words[i+2] >= words[3]) return 0;
                output = words[i+2];
            }
        }
        i += wc;
    }
    if (!output) return 0;
    size_t location = 0;
    for (size_t i = 5; i < n; i += words[i] >> 16) {
        unsigned wc = words[i] >> 16;
        if ((words[i] & 0xffffu) == 71) { // OpDecorate, Location = 30
            if (wc < 3) return 0;
            if (words[i+1] == output && words[i+2] == 30) {
                if (wc != 4 || location || words[i+3] != 0) return 0;
                location = i+3;
            }
        }
    }
    if (!location) return 0;
    words[location] = slot;
    return 1;
}
