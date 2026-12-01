#ifndef NX2A_VK_POOL_RESTORE_H
#define NX2A_VK_POOL_RESTORE_H
#include <stdint.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>

typedef int64_t (*vk_pool_unmapped_fn)(uint64_t addr, size_t n);
// Check once for ordinary fully mapped ranges. Only ranges containing a hole
// take the page walk; skipped destination bytes are left untouched.
static inline void vk_pool_copy_guest(uint8_t *dst, const uint8_t *src, size_t n, vk_pool_unmapped_fn unmapped) {
    if (!n) return;
    if (!unmapped || !unmapped((uintptr_t)src, n)) { memcpy(dst, src, n); return; }
    while (n) {
        size_t k = 4096 - ((uintptr_t)src & 4095);
        if (k > n) k = n;
        if (!unmapped((uintptr_t)src, k)) memcpy(dst, src, k);
        src += k; dst += k; n -= k;
    }
}

// The caller owns the guest range (no concurrent guest writes). Fill the
// replacement pages before moving them into place, as in the lazy swap path.
// Copy once rather than through a whole-pool malloc and a second memcpy.
// The temporary mapping is bounded to 16 MiB; completed chunks are anonymous.
// An error must not be treated as successful restoration by the caller.
static inline int vk_pool_restore_anon_checked(uint8_t *mem, uint64_t size, vk_pool_unmapped_fn unmapped) {
    const size_t chunk = 16u << 20;
    while (size) {
        size_t n = size > chunk ? chunk : (size_t)size;
        void *tmp = mmap(NULL,n,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (tmp == MAP_FAILED) return -1;
        vk_pool_copy_guest(tmp, mem, n, unmapped);
        if (mremap(tmp,n,n,MREMAP_MAYMOVE|MREMAP_FIXED,mem) != mem) {
            int error = errno;
            munmap(tmp,n);
            errno = error;
            return -1;
        }
        mem += n;
        size -= n;
    }
    return 0;
}
static inline int vk_pool_restore_anon(uint8_t *mem, uint64_t size) {
    return vk_pool_restore_anon_checked(mem, size, NULL);
}
#endif
