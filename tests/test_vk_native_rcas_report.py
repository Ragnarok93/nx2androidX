"""Retained native RCAS submissions are evidence, not display or memory savings."""
import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('trace_runtime', ROOT/'devtools/trace_runtime.py')
trace = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trace)


def record(ticket, path, w=1920, h=1080, strength=50, source_stage=0, attempts=0, allocations=0, resident=8294400):
    return (f'[dm] [perf] NATIVE_RCAS source={ticket} path={path} w={w} h={h} '
            f'strength={strength} source_stage={source_stage} alloc_attempts={attempts} '
            f'allocations={allocations} spatial_bytes={resident}')


class NativeRCASReport(unittest.TestCase):
    def setUp(self):
        self.assertTrue(hasattr(trace, "native_rcas_report"), "missing per-source RCAS report")

    def test_submissions_and_avoided_blits(self):
        rows = [record(1, 'direct'), record(2, 'staged', source_stage=1, attempts=2, allocations=2),
                record(3, 'direct', w=1280, h=720, strength=100),
                '[dm] [upscale] native RCAS direct source=4 1920x1080']
        result = trace.native_rcas_report(rows)
        self.assertEqual(result['valid_tickets'], 3)
        self.assertEqual(result['direct_tickets'], 2)
        self.assertEqual(result['staged_tickets'], 1)
        self.assertAlmostEqual(result['direct_fraction'], 2/3)
        self.assertEqual(result['identity_blits_avoided'], 2)
        self.assertEqual(result['logical_blit_payload_bytes_avoided'], 4*(1920*1080+1280*720))
        self.assertEqual(result['staged_crop_isolation_tickets'], 1)
        self.assertEqual(result['direct_spatial_bytes']['count'], 2)
        self.assertEqual(result['staged_spatial_bytes']['count'], 1)
        self.assertEqual(result['allocation_attempts'], 2)
        self.assertEqual(result['allocations'], 2)

    def test_missing_duplicate_and_inconsistent_records(self):
        missing = trace.native_rcas_report(['old capture'])
        self.assertIsNone(missing['direct_fraction'])
        self.assertIsNone(missing['identity_blits_avoided'])
        self.assertIsNone(missing['logical_blit_payload_bytes_avoided'])
        result = trace.native_rcas_report([
            record(1, 'direct'), record(1, 'direct'),
            record(2, 'direct'), record(2, 'staged'),
            record(3, 'direct', source_stage=1), record(4, 'staged', strength=0),
            record(5, 'staged', attempts=0, allocations=1), record(6, 'staged'),
            record(7, 'direct', w=0), '[dm] [perf] NATIVE_RCAS source=8 path=direct',
        ])
        self.assertEqual(result['records'], 10)
        self.assertEqual(result['duplicate_tickets'], 2)
        self.assertEqual(result['invalid_records'], 5)
        self.assertEqual(result['valid_tickets'], 1)
        self.assertEqual(result['direct_tickets'], 0)
        self.assertEqual(result['direct_fraction'], 0)
        self.assertEqual(result['identity_blits_avoided'], 0)
        self.assertEqual(result['staged_tickets'], 1)

    def test_capture_producer_emits_only_successful_native_post_paths(self):
        import subprocess
        import tempfile
        source = (ROOT/'nxnative/dm/android/gfx_vk_spatial.h').read_text()
        # This production block follows successful vkQueueSubmit, before
        # last-use publication. The baseline only logs every 120th direct frame.
        start = source.index('    if (native_grid && post && !flow && vk_pass_dump_user_active())') if '    if (native_grid && post && !flow && vk_pass_dump_user_active())' in source else source.index('    if (native_direct && ticket % 120')
        end = source.index('    if (stage_needed) stage->last_use', start)
        block = source[start:end]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define SP_IMAGE_COUNT 3
static struct { struct { uint64_t bytes; } image[SP_IMAGE_COUNT]; unsigned report_alloc_attempts,report_allocations; } g_spatial;
static int capture;
static char message[512];
static int vk_pass_dump_user_active(void) { return capture; }
#define VKLOG(...) snprintf(message,sizeof message,__VA_ARGS__)
static void submit(int native_grid,int post,int flow,int native_direct,int stage_needed) {
    uint64_t ticket=41;unsigned w=1920,h=1080;float sharpness=.5f;
    (void)native_grid;(void)post;(void)flow;(void)stage_needed;(void)sharpness;
    message[0]=0;
'''+block+r'''
}
int main(void) {
    g_spatial.image[0].bytes=100;g_spatial.image[1].bytes=200;g_spatial.image[2].bytes=300;
    g_spatial.report_alloc_attempts=2;g_spatial.report_allocations=1;
    submit(1,1,0,1,0);assert(!message[0]);
    capture=1;
    submit(1,1,0,1,0);
    assert(!strcmp(message,"[perf] NATIVE_RCAS source=41 path=direct w=1920 h=1080 strength=50 source_stage=0 alloc_attempts=2 allocations=1 spatial_bytes=600"));
    submit(1,1,0,0,1);
    assert(!strcmp(message,"[perf] NATIVE_RCAS source=41 path=staged w=1920 h=1080 strength=50 source_stage=1 alloc_attempts=2 allocations=1 spatial_bytes=600"));
    submit(0,1,0,0,0);assert(!message[0]);
    submit(1,0,0,0,0);assert(!message[0]);
    submit(1,1,1,0,0);assert(!message[0]);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)/'case.c'; src.write_text(code); exe = src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(src),'-o',str(exe)],check=True)
            result = subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
