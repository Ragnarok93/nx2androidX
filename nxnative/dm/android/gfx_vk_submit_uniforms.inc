// Android adaptation of seedds/nxnative 17af146f1. The async replay
// worker owns command bytes, but the Vulkan zero-copy buffers they point
// into remain writable by the guest. Freeze CPU uniforms at submit.
// The job owns CPU bytes until replay, then fence-owned scratch takes over.
enum { SU_SLOTS=4096, SU_BYTES=2*1024*1024, SU_PAGES=1<<20 };
typedef struct {
    uint64_t addr, epoch;
    uint32_t size, offset;
    VkBuffer buffer;
    VkDeviceSize gpu_offset;
} su_entry;
typedef struct {
    uint32_t pool_gen, used, taken, changed;
    uint64_t occupied[SU_SLOTS/64];
    su_entry slots[SU_SLOTS];
    uint8_t bytes[SU_BYTES];
} su_batch;
static __thread su_batch *su_current;
static unsigned su_live;
// Keep one CPU staging allocation between jobs. The exchange transfers
// exclusive ownership, including when replay and capture run concurrently.
static su_batch *su_spare;
static uint32_t su_dirty[SU_PAGES/32];
static int su_disabled;

// Monotonic exclusion across jobs, including writes completed between
// submit and replay. Collisions and reused addresses only cost coverage.
// A 4 GiB guest window costs 128 KiB. Never examine the worker's mutable
// in-flight lists from a guest thread.
static void su_write(uint64_t a, uint64_t n) {
    if (!n) return;
    if (n>UINT64_MAX-a || n>(1u<<28)) {
        __atomic_store_n(&su_disabled,1,__ATOMIC_RELEASE);
        return;
    }
    uint64_t last=(a+n-1)>>12;
    // Large render-target writes cover thousands of pages. Publish one
    // mask per word, preserving both partial ends and guest-window wrap.
    for (uint64_t p=a>>12;p<=last;p=(p|31)+1) {
        uint32_t *word=&su_dirty[(p%SU_PAGES)>>5];
        uint32_t mask=UINT32_MAX<<(p&31);
        if ((p>>5)==(last>>5)) mask&=UINT32_MAX>>(31-(last&31));
        if ((__atomic_load_n(word,__ATOMIC_RELAXED)&mask)!=mask)
            __atomic_fetch_or(word,mask,__ATOMIC_RELEASE);
    }
}
static int su_written(uint64_t a, uint64_t n) {
    if (__atomic_load_n(&su_disabled,__ATOMIC_ACQUIRE)) return 1;
    for (uint64_t p=a>>12;p<=((a+n-1)>>12);p++)
        if (__atomic_load_n(&su_dirty[(p%SU_PAGES)>>5],__ATOMIC_ACQUIRE)&(1u<<(p&31))) return 1;
    return 0;
}
static su_entry *su_find(su_batch *b, uint64_t a, uint64_t n) {
    unsigned h=(unsigned)(((a>>4)*UINT64_C(0x9e3779b97f4a7c15))>>52);
    for (unsigned i=0;i<8;i++) {
        unsigned j=(h+i)%SU_SLOTS;
        su_entry *e=&b->slots[j];
        if (!(b->occupied[j/64] & (UINT64_C(1)<<(j%64)))) {
            e->addr=0;
            return e;
        }
        if (e->addr==a && e->size==n) return e;
    }
    return NULL;
}
static void su_drop(su_batch *b) {
    if (!b) return;
    su_batch *empty=NULL;
    if (!__atomic_compare_exchange_n(&su_spare,&empty,b,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED))
        free(b);
    __atomic_fetch_sub(&su_live,1,__ATOMIC_RELAXED);
}
void *vk_su_capture(const uint64_t *handles, int count, size_t bytes) {
    const char *id=getenv("DM_GAME_ID"), *opt=getenv("DM_VK_SUBMIT_UNIFORMS");
    if (!id || (strcasecmp(id,"01007EF00011E000") && strcasecmp(id,"0100F2C0115B6000")) ||
        (opt && !atoi(opt)) || count<=0 || !bytes || __atomic_load_n(&su_disabled,__ATOMIC_ACQUIRE)) return NULL;
    // Protect full-size read-only vertex windows as well as small blocks.
    // Reserve the rest of the fixed arena for the small bindings even if
    // the game cycles through many different windows in one submission.
    unsigned windows=0;
    su_batch *b=NULL;
    const uint8_t *p=(const uint8_t *)(handles+count);
    while (bytes) {
        op_hdr hd;
        if (bytes<sizeof hd) goto reject;
        memcpy(&hd,p,sizeof hd);
        if (hd.size<sizeof hd || hd.size>bytes || (hd.size&7) || hd.op==OP_CALL ||
            hd.op==OP_JUMP || hd.op==OP_TRACE_WAIT_SYNC || hd.op==OP_TRACE_WAIT_EVENT) goto reject;
        const uint8_t *payload=p+sizeof hd;
        p+=hd.size; bytes-=hd.size;
        if (hd.op!=OP_BIND_UBO || hd.size!=sizeof hd+sizeof(p_bind_buf)) continue;
        p_bind_buf u; memcpy(&u,payload,sizeof u);
        uint64_t a=u.addr,n=u.size;
        int window=u.stage==0 && n==65536;
        if ((unsigned)u.stage>1 || (unsigned)u.index>=16 || !a || !n ||
            (n>4096 && !window) || (window && windows>=4) ||
            a>UINT64_MAX-n || su_written(a,n)) continue;
        if (!b) {
            if (__atomic_fetch_add(&su_live,1,__ATOMIC_RELAXED)>=4 ||
                (!(b=__atomic_exchange_n(&su_spare,NULL,__ATOMIC_ACQUIRE)) &&
                 !(b=malloc(sizeof *b)))) {
                __atomic_fetch_sub(&su_live,1,__ATOMIC_RELAXED);
                return NULL;
            }
            // Only published slots can be read. Reset 528 bytes instead
            // of touching all 4096 entries for every short submission.
            memset(b,0,offsetof(su_batch,slots));
            b->pool_gen=vk_pool_gen();
        }
        su_entry *e=su_find(b,a,n);
        if (!e || e->addr || n>SU_BYTES-b->used) continue;
        pthread_rwlock_rdlock(&g_pool_mu);
        int across=0;
        vkpool_t *pool=pool_lookup_locked(a,n,&across);
        // Only plain mapped upload pools, including CPU_CACHED | GPU_CACHED. No CPU_NO_ACCESS,
        // physical, virtual, shader, compressible, copied or nested pools.
        if (pool && !across && pool->zero_copy &&
            ((pool->flags & ~0x30)==2 || pool->flags==0x24) &&
            !__atomic_load_n(&pool->has_inner,__ATOMIC_ACQUIRE)) {
            memcpy(b->bytes+b->used,(const void *)(uintptr_t)a,n);
            *e=(su_entry){.addr=a,.size=(uint32_t)n,.offset=b->used};
            unsigned j=(unsigned)(e-b->slots);
            b->occupied[j/64]|=UINT64_C(1)<<(j%64);
            b->used+=(uint32_t)n;
            windows+=window;
        }
        pthread_rwlock_unlock(&g_pool_mu);
    }
    if (b && b->used && b->pool_gen==vk_pool_gen()) return b;
reject:
    su_drop(b);
    return NULL;
}
void vk_su_use(void *batch) {
    if (su_current) {
        static unsigned reports;
        if ((su_current->changed && reports<24) || reports<2) {
            VKLOG("submit uniforms: %u bytes captured, %u bindings materialized, %u changed before replay",
                  su_current->used,su_current->taken,su_current->changed);
            reports++;
        }
        su_drop(su_current);
    }
    su_current=batch;
}
static su_entry *su_get(uint64_t a, uint64_t n) {
    su_batch *b=su_current;
    if (!b || !a || !n || (n>4096 && n!=65536) || n>UINT64_MAX-a || b->pool_gen!=vk_pool_gen()) return NULL;
    su_entry *e=su_find(b,a,n);
    if (!e || !e->addr || su_written(a,n) || vk_gpu_pending(a,n)) return NULL;
    return e;
}
int vk_su_word(uint64_t a, uint64_t n, uint64_t pos, uint32_t *v) {
    su_entry *e=su_get(a,n);
    if (!e || n<4 || pos>n-4) return 0;
    memcpy(v,su_current->bytes+e->offset+pos,4);
    return 1;
}
int vk_su_bind(uint64_t a,uint64_t n,uint64_t epoch,VkBuffer *buf,VkDeviceSize *off) {
    su_entry *e=su_get(a,n);
    if (!e) return 0;
    if (!e->buffer || e->epoch!=epoch) {
        const void *data=su_current->bytes+e->offset;
        void *dst=vk_scratch(n,V.props.limits.minUniformBufferOffsetAlignment,&e->buffer,&e->gpu_offset);
        memcpy(dst,data,n);
        e->epoch=epoch;
        if (su_current->taken++<32 && n<=4096 && memcmp((const void *)(uintptr_t)a,data,n)) su_current->changed++;
    }
    *buf=e->buffer; *off=e->gpu_offset;
    return 1;
}
