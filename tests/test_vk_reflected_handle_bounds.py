"""Exercise the production reflected handle readers at guest address boundaries."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class ReflectedHandleBounds(unittest.TestCase):
    def test_address_wrap_and_wide_offsets(self):
        src=(A/'gfx_vk_exec.c').read_text()
        def extract(sig):
            a=src.index(sig)
            return src[a:src.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <limits.h>
#include <stddef.h>
typedef struct {uint64_t addr,size;} p_bind_buf;
static struct {p_bind_buf ubo[6][16];uint64_t tex[6][256],img[6][32],samp[6][128];} S;
static unsigned lookups,reads;static uint64_t address;
static void *vk_pool_of(uint64_t a,uint64_t n){assert(n==4);lookups++;address=a;return &S;}
static void vk_ubd_read(uint64_t a,uint64_t n,uint8_t *d){assert(n==4&&a==address);reads++;d[0]=42;}
'''+extract('static uint64_t c2_handle(')+'\n'+extract('static uint32_t ubo_word(')+r'''
int main(void){
    S.ubo[0][0]=(p_bind_buf){UINT64_MAX-3,32};
    assert(!ubo_word(0,0,8)&&!lookups&&!reads);
    assert(!ubo_word(0,0,0)&&!lookups&&!reads);
    S.ubo[0][0]=(p_bind_buf){4096,0};
    assert(ubo_word(0,0,0)==42&&address==4096&&reads==1);
    assert(!ubo_word(0,0,4)&&reads==1);
    S.ubo[0][0].size=UINT64_C(1)<<33;
    assert(ubo_word(0,0,(int64_t)INT32_MAX+8)==42&&address==4096ull+INT32_MAX+8&&reads==2);
    assert(!ubo_word(-1,0,0)&&!ubo_word(6,0,0)&&!ubo_word(0,16,0)&&!ubo_word(0,0,-1)&&reads==2);
    S.tex[0][0]=71;S.img[0][0]=72;S.tex[0][128]=73;S.samp[0][0]=74;
    assert(c2_handle(0,0x20)==71&&c2_handle(0,0x120)==72&&c2_handle(0,0x168)==73&&c2_handle(0,0x568)==74);
    assert(!c2_handle(-1,0x20)&&!c2_handle(6,0x20)&&!c2_handle(0,(int64_t)INT32_MAX+8));
    puts("reflected handle range and wide offset PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_array_and_pointer_offsets_are_widened_before_addition(self):
        src=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('ubo_word(st, b->reg, (int64_t)b->off + 4)',src)
        self.assertIn('ubo_word(st, b->reg, (int64_t)b->off + 8ll * k)',src)
        self.assertIn('c2_handle(st, (int64_t)b->off + 8ll * k)',src)
