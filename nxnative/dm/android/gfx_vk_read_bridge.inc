// Android adaptation of nx2android 48120b7 / 1ae8070. Translate read-only
// sparse spans via the existing NVN page table. Directly bind one physical
// range, otherwise gather into a buffer retired with the submitting fence.
// No page replacement or borrowing of a writable descriptor.
int nvn_sparse_buffer_runs(uint64_t,uint64_t,uint64_t *,uint64_t *,int);
enum { BRIDGE_PARTS=128, BRIDGE_LIMIT=128u<<20, BRIDGE_BUDGET=256u<<20 };
typedef struct { VkBuffer src; VkBufferCopy copy; } bridge_piece;
static int bridge_plan(uint64_t a,uint64_t bytes,int sparse,bridge_piece *pieces) {
    uint64_t addr[BRIDGE_PARTS],len[BRIDGE_PARTS];
    int runs=1, count=0;
    if (sparse) runs=nvn_sparse_buffer_runs(a,bytes,addr,len,BRIDGE_PARTS);
    else { addr[0]=a; len[0]=bytes; }
    uint64_t dst=0,base=0,end=0;
    for (int i=0;i<runs;i++) {
        uint64_t at=addr[i],left=len[i];
        if (!at || !left || left>UINT64_MAX-at || left>bytes-dst) return 0;
        while (left) {
            vkpool_t *p=vk_pool_of(at,1);
            if (!p || !p->buf || p->lo>at || p->hi<=at ||
                __atomic_load_n(&p->has_inner,__ATOMIC_ACQUIRE) ||
                p->boff>UINT64_MAX-(at-p->lo) || count==BRIDGE_PARTS) return 0;
            if (!sparse) {
                if (!count) { base=p->base; end=p->end; }
                if (p->base!=base || p->end!=end || at>=end || left>end-at) return 0;
            }
            uint64_t n=p->hi-at;
            if (n>left) n=left;
            // The upload CB executes ahead of main commands. Never move a
            // read before an unlanded inline update or pending GPU writer.
            if (!vk_tile_cpu_readable(at,n)) return 0;
            VkDeviceSize off=p->boff+(at-p->lo);
            if (off>UINT64_MAX-n || ((off|dst|n)&3)) return 0;
            pieces[count++]=(bridge_piece){p->buf,{off,dst,n}};
            at+=n; left-=n; dst+=n;
        }
    }
    return dst==bytes?count:0;
}

int vk_bridge_storage(uint64_t a,uint64_t n,int sparse,uint64_t epoch,VkDescriptorBufferInfo *out) {
    if (!a || !n || n>BRIDGE_LIMIT || n>V.props.limits.maxStorageBufferRange ||
        n>UINT64_MAX-a || !vk_sub_open()) return 0;
    bridge_piece pieces[BRIDGE_PARTS];
    int count=bridge_plan(a,n,sparse,pieces);
    if (!count) return 0;
    if (count==1 && !(pieces[0].copy.srcOffset%V.props.limits.minStorageBufferOffsetAlignment)) {
        *out=(VkDescriptorBufferInfo){pieces[0].src,pieces[0].copy.srcOffset,n};
        return 1;
    }
    // Same replay epoch and same physical segments, after rechecking the
    // write history above. Never retain the bridge past slot retirement.
    static struct {
        uint64_t epoch; uint32_t pools; int count; VkBuffer buf;
        bridge_piece pieces[BRIDGE_PARTS];
    } cache[4];
    static unsigned next;
    uint32_t pools=vk_pool_gen();
    size_t size=(size_t)count*sizeof *pieces;
    for (unsigned j=0;j<4;j++) {
        if (cache[j].epoch==epoch && cache[j].pools==pools && cache[j].count==count &&
            !memcmp(cache[j].pieces,pieces,size)) {
            *out=(VkDescriptorBufferInfo){cache[j].buf,0,n}; return 1;
        }
    }
    VkBuffer dst;
    VkBufferCreateInfo bi={VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,NULL,0,n,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_SHARING_MODE_EXCLUSIVE,0,NULL};
    if (vkCreateBuffer(V.dev,&bi,NULL,&dst)!=VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev,dst,&req);
    uint32_t type=vk_mem_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,0);
    VkDeviceMemory mem=VK_NULL_HANDLE;
    if (type==UINT32_MAX || req.size>BRIDGE_BUDGET ||
        atomic_load_explicit(&g_pool_retiring_bytes,memory_order_relaxed)>BRIDGE_BUDGET-req.size) goto fail;
    VkMemoryAllocateInfo ai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,req.size,type};
    if (vkAllocateMemory(V.dev,&ai,NULL,&mem)!=VK_SUCCESS) goto fail;
    if (vkBindBufferMemory(V.dev,dst,mem,0)!=VK_SUCCESS) {
        vkFreeMemory(V.dev,mem,NULL); goto fail;
    }
    VkCommandBuffer cb=vk_upload_cmd();
    vk_img_barrier_all(cb);
    for (int i=0;i<count;i++)
        vkCmdCopyBuffer(cb,pieces[i].src,dst,1,&pieces[i].copy);
    // The existing upload submission ends in a transfer-to-all barrier.
    pool_defer_free_buffer(dst,mem,req.size);
    unsigned j=next++%4;
    cache[j].epoch=epoch;cache[j].pools=pools;cache[j].count=count;cache[j].buf=dst;
    memcpy(cache[j].pieces,pieces,size);
    *out=(VkDescriptorBufferInfo){dst,0,n};
    return 1;
fail:
    vkDestroyBuffer(V.dev,dst,NULL);
    return 0;
}
