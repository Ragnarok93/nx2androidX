"""Exercise immutable handoff and independently retired native consumers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class NativePresentConsumers(unittest.TestCase):
    def test_snapshot_and_consumer_fence_ownership(self):
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>
typedef unsigned VkFence;
typedef struct vk_rs_variant { unsigned image,memory,format,aspect,layout; uint32_t logical_w,logical_h; _Atomic unsigned refs; } vk_rs_variant;
typedef struct { unsigned img,fmt,aspect,layout,w,h,d,layers,levels,samples,usage,vtype; void *guest; vk_rs_variant *present_backing; } vkimg_t;
static unsigned destroyed;
static void vk_rs_variant_destroy(vk_rs_variant *v) { if(v && atomic_fetch_sub(&v->refs,1)==1) ++destroyed; }
#include "gfx_vk_native_present.h"
int main(void) {
    vk_rs_variant v={.image=10,.memory=20,.format=3,.aspect=1,.layout=1,.logical_w=1920,.logical_h=1080,.refs=2}; // cache + queue
    vkimg_t owner={.img=10,.fmt=3,.aspect=1,.layout=1,.w=1920,.h=1080,.d=1,.layers=1,.levels=1,.samples=1,.usage=7,.vtype=1,.guest=(void*)1};
    vkimg_t queued=vk_native_present_snapshot(&owner,&v);
    assert(queued.img==10&&queued.w==1920&&queued.vtype==1&&queued.present_backing==&v&&!queued.guest);
    owner.img=99;owner.w=640;owner.guest=NULL;
    assert(queued.img==10&&queued.w==1920);
    vkimg_t last=queued;vk_native_present_retain(last.present_backing);
    vk_native_present_consumers slots={0};
    assert(vk_native_present_submit(&slots,1,&v)); // FG
    assert(vk_native_present_submit(&slots,2,&v)); // actual queue submit, independent of WSI acceptance
    assert(!vk_native_present_submit(&slots,2,&v)); // must retire exact previous incarnation
    assert(atomic_load(&v.refs)==5);
    vk_rs_variant_destroy(&v); // cache retirement
    vk_rs_variant_destroy(queued.present_backing); // FIFO retirement
    assert(!destroyed&&atomic_load(&v.refs)==3);
    vk_native_present_retire(&slots,1);vk_native_present_retire(&slots,1);
    assert(!destroyed&&atomic_load(&v.refs)==2);
    vk_native_present_retire(&slots,2);
    assert(!destroyed&&atomic_load(&v.refs)==1); // redraw still owns it
    assert(vk_native_present_submit(&slots,2,last.present_backing)); // reuse after verified retirement
    vk_rs_variant_destroy(last.present_backing);
    assert(!destroyed&&atomic_load(&v.refs)==1);
    vk_native_present_retire(&slots,2);assert(destroyed==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)

    def test_production_fifo_and_redraw_transfer(self):
        present = (ROOT/'gfx_vk_present.c').read_text()
        def block(start, end):
            a=present.index(start)
            return present[a:present.index(end,a)]
        drop=block('static void present_drop_last(void) {','static uint64_t g_pq_head')
        enqueue=block('    typeof(g_pq[0]) *e = &g_pq[g_pq_head % PQ_N];','    e->source_ns = source_ns;')
        dequeue=block('        typeof(g_pq[0]) e = g_pq[g_pq_tail % PQ_N];','        if (e.trace.source_ns)')
        redraw=block('                atomic_exchange(&g_redraw, 0);','                if (e.trace.source_ns) e.trace.work_begin_ns')
        release=block('        vk_rs_variant_destroy(e.physical.backing);','        pthread_mutex_lock(&g_pq_mu);')
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
typedef unsigned VkFence;
typedef struct vk_rs_variant { unsigned image,memory,format,aspect,layout; uint32_t logical_w,logical_h; _Atomic unsigned refs; } vk_rs_variant;
typedef struct { unsigned img,fmt,aspect,layout,w,h,d,layers,levels,samples,usage,vtype; vk_rs_variant *present_backing; } vkimg_t;
static unsigned destroyed;
static void vk_rs_variant_destroy(vk_rs_variant *v) { if(v && atomic_fetch_sub(&v->refs,1)==1) ++destroyed; }
#include "gfx_vk_native_present.h"
#include "gfx_vk_present_source.h"
static dm_present_source g_pq_source;
#define PQ_N 4
static struct entry { vkimg_t *im,native; uint64_t n; double period; int has_crop,crop[4];
    struct { vk_rs_variant *backing; } physical; } g_pq[PQ_N],g_last_present;
static unsigned g_pq_head,g_pq_tail;
static _Atomic int g_redraw;
'''+drop+r'''
static void push(vkimg_t *im,uint64_t n) {
    int front=1;double period=.025;const int *crop=NULL;
'''+enqueue+r'''
    ++g_pq_head;
}
static void pop(int current) {
'''+dequeue+r'''
    assert(g_pq_source.active_native==e.n&&!g_pq_source.submitted);
    if(current) {
'''+redraw+r'''
    }
'''+release+r'''
    ++g_pq_tail;
}
int main(void) {
    vk_rs_variant a={.image=10,.refs=2},b={.image=11,.refs=2},c={.image=12,.refs=2};
    vkimg_t source={.img=10,.present_backing=&a};
    push(&source,1);assert(!g_pq[0].im&&g_pq[0].native.img==10);
    source.img=11;source.present_backing=&b;
    push(&source,2);vk_rs_variant_destroy(&a);vk_rs_variant_destroy(&b); // cache retires
    pop(1);assert(!destroyed&&g_last_present.im==&g_last_present.native&&g_last_present.im->img==10);
    assert(!g_pq[0].native.present_backing&&atomic_load(&a.refs)==1);
    pop(1);assert(destroyed==1&&g_last_present.im->img==11&&atomic_load(&b.refs)==1);
    source.img=12;source.present_backing=&c;push(&source,3);vk_rs_variant_destroy(&c);
    pop(0);assert(destroyed==2&&g_last_present.im->img==11); // stale lifecycle
    present_drop_last();assert(destroyed==3&&!g_last_present.im);
    present_drop_last();assert(destroyed==3);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-I',str(ROOT),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
