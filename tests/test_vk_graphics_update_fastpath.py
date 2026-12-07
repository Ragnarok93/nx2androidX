"""Empty deferred queues bypass draw producer checks; malformed spans stay conservative."""
from pathlib import Path
import subprocess
import tempfile
import unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class GraphicsUpdateFastpath(unittest.TestCase):
    def test_empty_queue_and_range_boundaries(self):
        core=(A/'gfx_vk_core.c').read_text()
        start=core.index('int vk_ubd_overlaps(')
        end=core.index('// GPU writes to pool memory',start)
        overlap=core[start:end]
        start=core.find('int vk_ubd_has_pending(')
        pending=core[start:core.index('\n',start)] if start>=0 else ''
        execsrc=(A/'gfx_vk_exec.c').read_text()
        start=execsrc.index('static void graphics_updates_ready(')
        ready=execsrc[start:execsrc.index('\n}',start)+2]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
static struct {uint64_t lo,hi;} g_ubd[8];static int g_nubd;
typedef struct {void *mem;struct {unsigned flags;} d;struct {uint64_t size;} L;} tex_t;
typedef struct {int xfb;unsigned xfb_stride[4];} vkshader_t;
static struct {int rt_n,rt_has_col[8];tex_t rt_col[8];} S;
static struct {int has_xfb;} V={1};
static int g_lin_back=1,g_tf_on=1,g_xfb_on=1,lookups,lands;
static struct {uint64_t addr,size;} g_tf[4];
static vkshader_t shader={1,{4,0,0,0}};
static const vkshader_t *xfb_shader(void){lookups++;return &shader;}
static void vk_end_pass_land(void){lands++;g_nubd=0;}
#define NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET 1
'''+pending+'\n'+overlap+'\n'+ready+r'''
int main(int argc,char **argv){
    (void)argv;
    if(argc==2){g_ubd[0].lo=100;g_ubd[0].hi=200;g_nubd=1;assert(!vk_ubd_overlaps(150,0));return 0;}
    if(argc==3){g_ubd[0].lo=UINT64_MAX-8;g_ubd[0].hi=UINT64_MAX;g_nubd=1;assert(vk_ubd_overlaps(UINT64_MAX-4,10));return 0;}
    for(int i=0;i<10000;i++){graphics_updates_ready();}assert(!lookups&&!lands);
    g_ubd[0].lo=100;g_ubd[0].hi=200;g_nubd=1;
    assert(vk_ubd_overlaps(99,2)&&vk_ubd_overlaps(199,1)&&!vk_ubd_overlaps(200,1)&&!vk_ubd_overlaps(99,1));
    S.rt_n=1;S.rt_has_col[0]=1;S.rt_col[0]=(tex_t){(void *)(uintptr_t)120,{1},{8}};graphics_updates_ready();assert(lands==1&&!lookups);
    g_nubd=1;S.rt_n=0;g_tf[0].addr=150;g_tf[0].size=4;graphics_updates_ready();assert(lands==2&&lookups==1);
    g_nubd=1;g_tf[0].addr=300;graphics_updates_ready();assert(lands==2&&lookups==2&&g_nubd==1);
    puts("10000 no-update draws: 0 transform-feedback lookups; overlap and producer ordering PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            for args in ([],['zero'],['wrap','range']):
                with self.subTest(args=args):
                    subprocess.run([str(exe),*args],check=True,timeout=5)
