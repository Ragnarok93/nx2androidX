// Adapted from shirai91/nx2android 5d8b2d2. Scope crash records to this
// device, driver cache UUID, translated module and exact view variant.
// No marker on an app kill, a failed VkResult or another thread's crash.
#include <fcntl.h>
typedef struct {
    uint64_t shader, um, im, r32, module;
    uint32_t vendor, device, driver, version;
    uint8_t uuid[VK_UUID_SIZE];
} compute_fault;
enum { MAX_COMPUTE_FAULTS=64 };
static compute_fault compute_faults[MAX_COMPUTE_FAULTS];
static unsigned compute_fault_count;
static int compute_fault_fd=-1;

static void compute_fault_init(void) {
    const char *dir=getenv("DM_VK_PCACHE_DIR");
    const char *enable=getenv("DM_VK_COMPUTE_CRASH_SKIP");
    if (!dir || *dir!='/' || (enable && !atoi(enable))) return;
    char path[1024];
    int n=snprintf(path,sizeof path,"%s/compute-faults-v1.bin",dir);
    if (n<=0 || n>=(int)sizeof path) return;
    int fd=open(path,O_CREAT|O_RDWR|O_APPEND|O_CLOEXEC|O_NOFOLLOW,0600);
    if (fd<0) return;
    ssize_t bytes=read(fd,compute_faults,sizeof compute_faults);
    if (bytes<0 || (size_t)bytes%sizeof(compute_fault)) { close(fd); return; }
    compute_fault_count=(unsigned)((size_t)bytes/sizeof(compute_fault));
    if (compute_fault_count==MAX_COMPUTE_FAULTS) close(fd);
    else compute_fault_fd=fd;
}
static int compute_fault_match(compute_fault *out,const vkshader_t *cs,
                               uint64_t um,uint64_t im,uint64_t r32) {
    if ((!compute_fault_count && compute_fault_fd<0) || !cs->spv || !cs->nspv) return 0;
    uint64_t hash=UINT64_C(14695981039346656037);
    for (uint32_t i=0;i<cs->nspv;i++) hash=(hash^cs->spv[i])*UINT64_C(1099511628211);
    *out=(compute_fault){cs->key,um,im,r32,hash,V.props.vendorID,V.props.deviceID,
                          (uint32_t)V.driver_id,V.props.driverVersion,{0}};
    memcpy(out->uuid,V.props.pipelineCacheUUID,VK_UUID_SIZE);
    for (unsigned i=0;i<compute_fault_count;i++)
        if (!memcmp(out,&compute_faults[i],sizeof *out)) return 1;
    return 0;
}
static void compute_fault_note(const compute_fault *record) {
    if (record->shader && compute_fault_fd>=0) {
        ssize_t written=write(compute_fault_fd,record,sizeof *record);
        (void)written;
    }
}
