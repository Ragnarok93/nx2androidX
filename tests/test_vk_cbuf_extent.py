import subprocess
import tempfile
import unittest
from pathlib import Path

ANDROID = Path(__file__).resolve().parents[1] / "nxnative/dm/android"


class CbufExtent(unittest.TestCase):
    def test_proven_graphics_ranges(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "extent"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", ANDROID,
                            "-x", "c", "-", "-o", exe], input=r"""
#include <assert.h>
#include <stdint.h>
enum { RK_CBUF, RD_UBO };
typedef struct { int kind, desc, count; unsigned binding; } dmsv_bind;
#include "gfx_vk_cbuf_extent.h"
#define OP(n,x) (((n)<<16)|(x))
static dmsv_bind b={RK_CBUF,RD_UBO,1,7};
static unsigned extent(uint32_t *w, unsigned nw) {
    uint16_t out=0;
    vk_cb_extents(w,nw,&b,1,&out);
    return out;
}
int main(void) {
    uint32_t w[]={0x07230203,0x10000,0,64,0,
        OP(4,71),18,33,7, OP(3,71),5,2, OP(5,72),5,0,35,0, OP(4,71),4,6,16,
        OP(4,21),1,32,0, OP(3,22),2,32, OP(4,23),3,2,4,
        OP(4,43),1,7,4096, OP(4,43),1,8,0, OP(4,43),1,9,33,
        OP(4,28),4,3,7, OP(3,30),5,4, OP(4,32),6,2,5,
        OP(4,59),6,18,2, OP(5,54),10,11,0,12,
        OP(6,65),13,14,18,8,9, OP(7,66),15,16,18,8,8,8,
        OP(4,83),6,20,18};
    unsigned n=sizeof(w)/sizeof(w[0])-4;
    assert(extent(w,n)==544);
    assert(extent(w,n+4)==0); // pointer escapes via CopyObject
    assert(extent(w,n-1)==0);
    w[n-2]=16; assert(!extent(w,n)); // dynamic vector index
    w[n-2]=8; w[n-1]=9; assert(!extent(w,n)); // invalid lane
    w[n-1]=8; assert(extent(w,n)==544);
    b.count=2; assert(!extent(w,n)); b.count=1;
    w[20]=32; assert(!extent(w,n)); // stride
    w[20]=16; assert(extent(w,n)==544);
    // The last index can come from an arbitrary input masked to 33,
    // scaled by 33 and selected alongside the constant path.
    uint32_t q[160]={0};
    for (unsigned i=0;i<n-13;i++) q[i]=w[i];
    unsigned z=n-13;
    uint32_t dyn[]={OP(5,199),1,31,30,9, OP(5,132),1,32,31,9,
                    OP(6,169),1,33,40,32,9, OP(6,65),13,14,18,8,33};
    for(unsigned i=0;i<22;i++) q[z+i]=dyn[i];
    assert(extent(q,z+22)==(33*33+1)*16);
    q[z+15]=30; assert(!extent(q,z+22)); // unknown second arm
    q[z+15]=9; q[z]=OP(5,128); assert(!extent(q,z+22));
    q[z]=OP(5,199);q[z+9]=7;assert(!extent(q,z+22)); // exceeds buffer
    q[z+9]=9;q[z+10]=OP(6,169);q[z+14]=31;
    assert(extent(q,z+22)==544);
    // Reject arithmetic overflow instead of wrapping to a small prefix.
    q[z]=OP(5,128);q[z+3]=7;q[z+4]=9;
    for(unsigned i=5;i+3<z;i+=q[i]>>16) if(q[i]==OP(4,43)&&q[i+2]==7)q[i+3]=0xfffffff0u;
    assert(!extent(q,z+22));
    w[n-7]=0; assert(!extent(w,n));
    return 0;
}
""", text=True, check=True)
            subprocess.run([exe], check=True)
