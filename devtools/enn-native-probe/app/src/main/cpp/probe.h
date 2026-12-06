#pragma once
#include <cstdint>
#include <ostream>
#include <vector>
// ABI field layouts and C entry points cross-checked against upstream
// ExecuTorch backends/samsung/runtime/enn_type.h and enn_api_implementation.h.
// Compatibility on Exynos 2400 is NOT established by that upstream project.
struct Buffer { void* va; uint32_t size, offset; };
struct Counts { uint32_t inputs, outputs; };
struct Api {
 int (*init)(); int (*deinit)();
 int (*open)(const char*,uint32_t,uint64_t*); int (*close)(uint64_t);
 int (*allocate)(uint64_t,Buffer***,Counts*,int,bool);
 int (*release)(Buffer**,int32_t); int (*execute)(uint64_t);
};
bool probe(const Api&,const std::vector<char>&,unsigned,std::ostream&);
