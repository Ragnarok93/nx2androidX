#pragma once
/* An explicit mobile-only opt-in; never lower a game's own pool or override -1. */
enum { UE_POOL_MAX_MIB = 1024 };
static inline int ue_pool_target(const char *s) {
    if (!s) return 0;
    if (!*s) return -1;
    int n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return -1;
        n = n * 10 + (*s - '0');
        if (n > UE_POOL_MAX_MIB) return -1;
    }
    return n;
}
static inline int ue_pool_raise(int cur, int target) {
    return target > 0 && target <= UE_POOL_MAX_MIB && cur > 0 && cur < target;
}
