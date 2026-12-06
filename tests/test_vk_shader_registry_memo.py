"""Thread-local positive shader lookups preserve exact keys and noncompiling misses."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class ShaderRegistryMemo(unittest.TestCase):
    def test_cached_lookup_and_concurrent_readers(self):
        source=(A/"gfx_vk_shader.c").read_text()
        a=source.index("static __thread struct { uint64_t key; int stage; vkshader_t *shader; } g_shader_memo")
        b=source.index("\n}",source.index("vkshader_t *vk_shader_cached(",a))+2
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
typedef struct {uint64_t key;int stage;} vkshader_t;
static vkshader_t entries[128][6];
static atomic_uint locks, lookups;
static pthread_mutex_t g_sh_mu=PTHREAD_MUTEX_INITIALIZER;
static int g_shaders;
static int counted_lock(pthread_mutex_t *mu){atomic_fetch_add(&locks,1);return pthread_mutex_lock(mu);}
#define pthread_mutex_lock counted_lock
static void *nvn_hm_get(void *map,const void *p){(void)map;const uint64_t *k=p;atomic_fetch_add(&lookups,1);if(k[0]>=128||k[1]>=6)return NULL;if(k[0]==127)return (void*)1;return &entries[k[0]][k[1]];}
''' + source[a:b] + r'''
static vkshader_t *vk_shader_q(uint64_t key,int stage,int quiet){(void)quiet;return vk_shader_cached(key,stage);}
static void *run(void *unused){(void)unused;vkshader_t *p=vk_shader_cached(42,1);assert(p==&entries[42][1]);for(int i=0;i<10000;i++)assert(vk_shader_cached(42,1)==p);return NULL;}
int main(void){
 for(int i=0;i<128;i++)for(int j=0;j<6;j++){entries[i][j].key=i;entries[i][j].stage=j;}
 run(NULL);printf("10001 requests: %u locks, %u map probes\n",atomic_load(&locks),atomic_load(&lookups));assert(atomic_load(&locks)==1&&atomic_load(&lookups)==1);
 pthread_t workers[4];for(int i=0;i<4;i++)assert(!pthread_create(&workers[i],NULL,run,NULL));for(int i=0;i<4;i++)assert(!pthread_join(workers[i],NULL));assert(atomic_load(&locks)==5);
 for(unsigned i=0;i<100000;i++){uint64_t k=(i*37u)%127;int s=(i/127)%6;assert(vk_shader_cached(k,s)==&entries[k][s]);}
 assert(!vk_shader_cached(127,0));assert(!vk_shader_cached(128,0));assert(!vk_shader_cached(42,6));
 assert(vk_shader(42,2)==&entries[42][2]);puts("exact key/stage, collisions, negative/missing entries, four concurrent threads PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror","-pthread","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_demand_publication_wiring(self):
        source=(A/"gfx_vk_shader.c").read_text()
        demand=source.split("static vkshader_t *vk_shader_q(uint64_t key, int stage, int quiet) {",1)[1].split("\n}",1)[0]
        self.assertLess(demand.index("shader_memo_get(key,stage)"),demand.index("pthread_mutex_lock(&g_sh_mu)"))
        self.assertEqual(demand.count("return shader_memo_put(key,stage,s);"),3)
        self.assertLess(demand.index("nvn_hm_put(&g_shaders, &hk, s);"),demand.rindex("return shader_memo_put(key,stage,s);"))
