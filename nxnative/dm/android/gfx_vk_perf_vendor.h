#pragma once
#include <stdint.h>

// The Qualcomm KGSL property is not an Xclipse performance interface.
// Preserve the legacy unknown-vendor path for non-Vulkan frontends.
static inline int dm_perf_vendor_kgsl(uint32_t vendor) {
    return !vendor || vendor==0x5143;
}
// Do not narrow the Samsung replay worker to one prime core under the
// automatic demand policy. Explicit prime/big requests remain testable.
static inline int dm_perf_vendor_need_pin(uint32_t vendor) {
    return vendor && vendor!=0x144d;
}
