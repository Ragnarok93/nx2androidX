"""Validate the final-stage position rewrite and compare its arithmetic with NVN selectors."""
import ctypes as ct
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

A = Path(__file__).resolve().parents[1]/'nxnative/dm/android'
U = ct.c_uint32
P = ct.POINTER(U)


def module(block, geometry):
    words = [0x07230203, 0x10000, 0, 16, 0]

    def op(code, *args):
        words.extend([((len(args)+1)<<16)|code, *args])

    op(17, 1)  # Shader
    if geometry:
        op(17, 2)
    op(14, 0, 1)
    op(15, 3 if geometry else 0, 9, 0x6e69616d, 0, 6)
    if geometry:
        op(16, 9, 19)  # input points
        op(16, 9, 27)  # output points
        op(16, 9, 26, 2)
    if block:
        op(72, 4, 0, 11, 0)
        op(71, 4, 2)
    else:
        op(71, 6, 11, 0)
    op(19, 1)
    op(22, 2, 32)
    op(23, 3, 2, 4)
    if block:
        op(30, 4, 3)
    op(32, 5, 3, 4 if block else 3)
    op(59, 5, 6, 3)
    op(33, 7, 1)
    op(46, 4 if block else 3, 8)
    op(54, 1, 9, 0, 7)
    op(248, 10)
    op(62, 6, 8)
    if geometry:
        op(218)
        op(62, 6, 8)
        op(218)
    op(253)
    op(56)
    return words


class Position(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.root = Path(tmp.name)
        src = cls.root/'wrap.c'
        src.write_text('''
#include "gfx_vk_spv_position.h"
unsigned patch(uint32_t *w, unsigned n, unsigned k, uint32_t *dst) {
    unsigned size=0;
    uint32_t *p=dm_spv_position(w,n,k,&size);
    if (!p) return 0;
    if (size>512) abort();
    memcpy(dst,p,size*4);free(p);return size;
}
unsigned key(unsigned x,int depth) {
    uint8_t sw[4];
    for(unsigned i=0;i<4;i++)sw[i]=(x>>(3*i))&7;
    return dm_position_key(sw,depth);
}
''')
        lib = cls.root/'wrap.so'
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-shared','-fPIC',
                        '-I',str(A),str(src),'-o',str(lib)],check=True)
        cls.lib = ct.CDLL(str(lib))
        cls.lib.patch.argtypes = [P,U,U,P]
        cls.lib.key.argtypes = [U,ct.c_int]

    def patch(self, w, k):
        out = (U*512)()
        n = self.lib.patch((U*len(w))(*w),len(w),k,out)
        return out[:n]

    def test_arithmetic(self):
        w = module(True,False)
        src = [2.,-3.,5.,8.]
        for x in range(4096):
            for depth in (0,1):
                key = self.lib.key(x,depth)
                self.assertEqual(key, (0 if x==8 else x*2)+depth)
                if not key:
                    continue
                patched = self.patch(w,key)
                self.assertTrue(patched)
                i, values, result = 5, {}, None
                while i<len(patched):
                    code = patched[i]&65535
                    length = patched[i]>>16
                    self.assertGreater(length,0)
                    a = patched[i+1:i+length]
                    if code==43 and a[0]==2:
                        values[a[1]]=struct.unpack('f',struct.pack('I',a[2]))[0]
                    elif code==81:
                        values[a[1]]=src[a[3]]
                    elif code==127:
                        values[a[1]]=-values[a[2]]
                    elif code==133:
                        values[a[1]]=values[a[2]]*values[a[3]]
                    elif code==129:
                        values[a[1]]=values[a[2]]+values[a[3]]
                    elif code==80:
                        result=[values[j] for j in a[2:]]
                    i+=length
                if x==8:
                    result[1]*=-1  # dynamic viewport Y inversion
                sel=[((x>>(3*j))&7)^(j*2) for j in range(4)]
                expected=[src[v//2]*(-1 if v&1 else 1) for v in sel]
                if depth:
                    expected[2]=(expected[2]+expected[3])*.5
                self.assertEqual(result,expected)

    def test_interfaces_and_rejection(self):
        for block in (False,True):
            for geometry in (False,True):
                w=module(block,geometry)
                out=self.patch(w,0x1fff)
                self.assertTrue(out)
                self.assertEqual(out.count((4<<16)|61),2 if geometry else 1)
                self.assertFalse(self.patch(w,0))
                self.assertFalse(self.patch(w[:12],1))
                w[5]=0
                self.assertFalse(self.patch(w,1))

    @unittest.skipUnless(shutil.which('spirv-val'),'SPIR-V Tools required')
    def test_vulkan_validation(self):
        p=self.root/'shader.spv'
        for block in (False,True):
            for geometry in (False,True):
                for key in (1,0x1ffe,0x1fff):
                    out=self.patch(module(block,geometry),key)
                    p.write_bytes(struct.pack('<%dI'%len(out),*out))
                    subprocess.run(['spirv-val','--target-env','vulkan1.1',str(p)],check=True)
