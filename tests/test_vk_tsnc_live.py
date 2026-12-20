"""Exercise the production shader and guest-content checks on a host."""
import ctypes as c
import csv
import importlib.util
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1]/'nxnative/dm'
VK = DM/'android'
NVN = DM/'gfx/nvn'
TEX = DM/'gfx/tex'


def module(mode=0, mismatch=None):
    # Small instruction streams for the recognizer. A separate test uses
    # complete compiled shaders with the same patterns.
    w = [0x07230203,0x10000,0,128,0]
    def op(code,*args):
        w.extend([((1+len(args))<<16)|code,*args])
    op(15,4,11,0x6e69616d,0)
    for j in range(3):
        op(71,20+j,34,1)
        op(71,20+j,33,j+1)
        op(59,9,20+j,0)
    op(54,6,11,0,7)
    op(248,12)
    for j in range(3):
        op(61,8,30+j,20+j)
        if j==2 and mismatch=='block':
            op(248,13)
        uv = 51 if j==2 and mismatch=='uv' else 50
        arg = 61 if j==2 and mismatch=='lod' else 60
        extra = {0:(),1:(2,arg),2:(4,62,arg),3:(8,arg)}[mode]
        op(88 if mode else 87,5,40+j,30+j,uv,*extra)
    if mismatch=='reuse':
        op(87,5,70,31,50)
    op(253)
    op(56)
    return w


@unittest.skipUnless(shutil.which('cc'),'host C compiler required')
class LiveCheck(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.root = Path(tmp.name)
        tex = (VK/'gfx_vk_tex.c').read_text()
        start = tex.index('static uint64_t pkg_hash(')
        hash_fn = tex[start:tex.index('\n}',start)+2]
        cap = (VK/'gfx_vk_surface_capture.inc').read_text()
        header = (VK/'gfx_vk.h').read_text()
        def region(source,start,end):
            begin = source.index(start)
            return source[begin:source.index(end,begin)]
        parts = (region(header,'typedef struct vkimg vkimg_t;', 'typedef struct vk_rs_variant {')
                 +region(header,'enum { RD_UBO','#include "gfx_vk_descriptor_traits.h"')
                 +region(cap,'enum { SC_BYTES','} surface_binding_t;')+'} surface_binding_t;\n'
                 +region(cap,'static surface_binding_t surface_binding(','static void surface_usage('))
        fixture = Path(__file__).with_name('vk_tsnc_live_fixture.c').read_text()
        fixture = fixture.replace('/* PRODUCTION */',parts)
        fixture = fixture.replace('/* MODULE */',','.join(map(str,module())))
        fixture = fixture.replace('/* HEADER */',next(x for x in cap.splitlines() if 'fputs("role' in x))
        src = cls.root/'run.c'
        src.write_text(r"""
#include <assert.h>
#include <stdlib.h>
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#include "nvn_deswizzle.h"
#include "gfx_vk_tsnc_spv.h"
typedef struct {VkFormat vk; int compressed,dec;} vkfmt_t;
static const vkfmt_t *vk_fmt(int fmt) {
    static const vkfmt_t bc1={VK_FORMAT_BC1_RGBA_SRGB_BLOCK,1,0};
    return fmt==0x46 ? &bc1 : NULL;
}
static int dirty;
static int nvn_dirty_since_span(const void *span,const void *addr,size_t n,uint64_t stamp) {
    return !span || !addr || !n || stamp!=4 || (++dirty==2);
}
""" + hash_fn + fixture + r"""
int check(const uint32_t *w,unsigned n,unsigned set) {
    const unsigned slots[]={1,2,3};
    return nx_tsnc_shared_sample(w,n,set,slots);
}
int test_snapshot(int mode) {
    tex_t t={.d={.target=NVN_TEXTURE_TARGET_2D,.format=0x46,.width=127,.height=65,.depth=1,.levels=7}};
    nvn_tex_layout(&t.d,&t.L);
    t.mem=calloc(1,t.L.size);
    assert(t.mem);
    VkComponentMapping sw={0};
    if (mode==1 || mode==2) {
        uint8_t tail[8]={0,0,0,0,3};
        assert(!nvn_swizzle(&t.d,6,0,tail,8,t.mem));
        if (mode==2) sw.a=VK_COMPONENT_SWIZZLE_ONE;
    }
    uint64_t hash=pkg_hash(t.mem,t.L.size);
    if (mode==3) t.mem[0]=1;
    dirty=mode==4 ? 0 : -10;
    if (mode==5) t.L.size--;
    if (mode==6) t.d.flags=NVN_TEXTURE_FLAGS_SPARSE;
    int result=vk_tsnc_snapshot(&t,hash,&t,4,VK_FORMAT_BC1_RGBA_SRGB_BLOCK,sw);
    free(t.mem);
    return result;
}
""")
        out = cls.root/'live.so'
        subprocess.run(['cc','-std=gnu11','-O2','-shared','-fPIC','-Werror',
                        '-I'+str(DM/'third_party/vulkan-headers/include'),'-I'+str(VK),
                        '-I'+str(NVN),'-I'+str(NVN/'include'),'-I'+str(TEX),str(src),
                        str(NVN/'nvn_tex.c'),str(TEX/'nvn_deswizzle.c'),'-lm','-o',str(out)],check=True)
        cls.lib = c.CDLL(str(out))

    def check(self,w,set_id=1):
        return self.lib.check((c.c_uint32*len(w))(*w),len(w),set_id)

    def test_replay_to_report(self):
        spec = importlib.util.spec_from_file_location('tsnc_candidates',
            DM.parents[1]/'devtools/tsnc_candidates.py')
        tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tool)
        path = self.root/'surface_usage.tsv'
        self.lib.capture.restype = None
        for mode,reason in [('valid',None),('sampler','sampler'),('alias','alias'),
                            ('transparent','content'),('write','ownership')]:
            with self.subTest(mode=mode):
                self.lib.capture(bytes(path),ord(mode[0]))
                with path.open() as f:
                    rows = list(csv.DictReader(f,delimiter='\t'))
                # Each draw repeats twice, with one marker and one set of
                # three rows recorded per capture despite the repetition.
                self.assertEqual(len(rows),8)
                result = tool.screen([rows])
                self.assertEqual(result['rejected_checks'],{reason:2} if reason else {})
                self.assertEqual(result['disjoint_positive_triplets'],int(reason is None))

    def test_shared_sample(self):
        for mode in range(3):
            self.assertEqual(self.check(module(mode)),mode+1)
            for reason in ('uv','block','reuse'):
                self.assertEqual(self.check(module(mode,reason)),0)
            if mode:
                self.assertEqual(self.check(module(mode,'lod')),0)
        self.assertEqual(self.check(module(3)),0)
        self.assertEqual(self.check(module(),0),0)
        self.assertEqual(self.check(module()+[0]),0)
        self.assertEqual(self.check(module()+[4<<16]),0)

    def test_content(self):
        self.assertEqual([self.lib.test_snapshot(i) for i in range(7)],[1,0,1,0,0,0,0])

    @unittest.skipUnless(shutil.which('glslc'),'glslc required')
    def test_compiled(self):
        for expr,expected in [('uv',1),('uv*2.0',0)]:
            src = self.root/'sample.frag'
            src.write_text("""#version 450
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(set=1,binding=1) uniform sampler2D a;
layout(set=1,binding=2) uniform sampler2D b;
layout(set=1,binding=3) uniform sampler2D d;
void main(){color=texture(a,uv)+texture(b,uv)+texture(d,""" + expr + ');}')
            out = src.with_suffix('.spv')
            subprocess.run(['glslc','-O',str(src),'-o',str(out)],check=True)
            data = out.read_bytes()
            self.assertEqual(self.check(struct.unpack('<%dI'%(len(data)//4),data)),expected)
