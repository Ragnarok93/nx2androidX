"""Guest transfer bounds and byte-stride conversion cannot wrap or truncate."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class TransferBounds(unittest.TestCase):
    def test_bounds_and_block_footprint(self):
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <limits.h>
#include "gfx_vk_transfer_bounds.h"
#include "gfx_vk_readback_span.h"
int main(void){
    assert(dm_transfer_layer(1,-1,1)==UINT32_MAX);
    assert(dm_transfer_layer(0,2,1)==2);
    assert(dm_transfer_layer(1,0,1)==1);
    assert(dm_transfer_layer(0,2,0)==0);
    assert(!dm_transfer_subresource(64,4,32,0,1));
    assert(!dm_transfer_subresource(2,4,0,3,2));
    assert(!dm_transfer_subresource(2,4,0,0,0));
    assert(!dm_transfer_subresource(2,4,0,UINT32_MAX,2));
    assert(dm_transfer_subresource(2,4,1,2,2));
    assert(!dm_transfer_axis(16,2,UINT32_MAX));
    assert(!dm_transfer_axis(16,-1,1));
    assert(!dm_transfer_axis(16,0,0));
    assert(dm_transfer_axis(16,12,4));
    uint32_t r,h;
    assert(!dm_transfer_pitch(8,4,4,16,17,0,&r,&h));
    assert(!dm_transfer_pitch(8,4,4,16,INT64_MAX-15,0,&r,&h));
    assert(!dm_transfer_pitch(8,4,4,16,32,65,&r,&h));
    assert(dm_transfer_pitch(7,4,4,16,32,64,&r,&h)&&r==8&&h==8);
    assert(dm_readback_span(7,7,1,3,r,h,4,4,16)==192);
    assert(dm_transfer_pitch(7,4,4,16,0,64,&r,&h)&&r==0&&h==8);
    assert(dm_transfer_pitch(7,4,4,16,0,0,&r,&h)&&!r&&!h);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_native_buffer_check_precedes_recording(self):
        src=(A/'gfx_vk_exec.c').read_text().split('static void copy_b2t(',1)[1].split('\n}',1)[0]
        check=src.index('vk_buf_at(c->src,bytes,&b,&o)')
        self.assertLess(src.index('bytes=dm_readback_span('),check)
        self.assertLess(check,src.index('vkCmdCopyBufferToImage('))
        self.assertLess(check,src.index('vkCmdCopyImageToBuffer('))
