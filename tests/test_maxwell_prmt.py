"""Maxwell PRMT regression through the actual Vulkan translator, no game data.
Opcode encodings adapted from seedds/nxnative's Maxwell PRMT/FTZ fixtures.
"""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT / 'nxnative/dm/gfx/tools/dmsh_xlate/dmsh_xlate.csproj'
SCHED, NOP, EXIT = 0x001f8000fc0007e0, 0x50b0000000070f00, 0xe30000000007000f

def code(*insts):
    return b''.join(struct.pack('<4Q', SCHED, *(tuple(insts[k:k+3])+(NOP,NOP))[:3])
                    for k in range(0,len(insts),3))

def prmt(form, mode):
    top = {'r':0x5bc,'i':0x36c,'c':0x4bc,'rc':0x53c}[form] << 52
    fields = 4 | 1 << 8 | 7 << 16 | mode << 48
    if form == 'r': fields |= 2 << 20 | 3 << 39
    elif form == 'i': fields |= 0x3210 << 20 | 3 << 39
    elif form == 'c': fields |= 3 << 34 | 5 << 20 | 3 << 39
    else: fields |= 3 << 34 | 5 << 20 | 2 << 39
    return top | fields

@unittest.skipUnless(shutil.which('dotnet'), 'dotnet SDK required')
class MaxwellPrmt(unittest.TestCase):
    def test_all_modes_and_operand_forms_translate_and_validate(self):
        with tempfile.TemporaryDirectory(prefix='nx_prmt_') as d:
            work = Path(d)
            build = work / 'tool'
            subprocess.run(['dotnet','build',str(PROJECT),'-c','Release','-o',str(build)],
                           cwd=ROOT, check=True, timeout=300, capture_output=True, text=True)
            jobs = []
            for form in ('r','i','c','rc'):
                for mode in range(7):
                    name = f'{form}{mode}'
                    path = work / (name+'.bin')
                    # Live dynamic data from thread ID, result stored into shared memory.
                    path.write_bytes(code(*(0xf0c8000000070000 | 0x21 << 20 | r for r in (1,2,3)),
                                          prmt(form,mode),0xef5c000000070000 | 4 | 255 << 8 | 12 << 20,EXIT))
                    jobs.append(dict(key=name,stage='cs',code=str(path),tex={},img={},attr={},fout={},local=[32,1,1],debug=True,shared=512))
            # SR_VARIABLE_RATE (132) is packed 1x1 for full-rate shading.
            # Store its value to shared memory to prevent dead-code removal.
            rate = work / 'variable_rate.bin'
            rate.write_bytes(code(0xf0c8000000070000 | 132 << 20 | 4,
                                  0xef5c000000070000 | 4 | 255 << 8 | 12 << 20, EXIT))
            jobs.append(dict(key='variable_rate',stage='cs',code=str(rate),tex={},img={},attr={},fout={},local=[32,1,1],debug=True,shared=512))
            # PIXLD.MYINDEX with RZ, zero offset and PT destination predicate.
            # Graphics SPH: fragment stage (5), one output component in R0.
            pix = work / 'sample_index.bin'
            header = [0] * 20
            header[0] = 5 << 10
            header[18] = 1
            pix.write_bytes(struct.pack('<20I', *header) +
                            code((int('1110111111101', 2) << 51) | (255 << 8) | (7 << 16) | (5 << 31) | (7 << 45), EXIT))
            jobs.append(dict(key='sample_index',stage='ps',code=str(pix),tex={},img={},attr={},fout={'0':'uint'},local=[1,1,1],debug=True))
            # Dynamic raw FP32 bits from S2R, compared with RZ. Only the
            # flagged FSET/FCMP must emit a bit-level subnormal classifier.
            for op in ('fset', 'fcmp'):
                for ftz in (False, True):
                    name = f'{op}_{int(ftz)}'
                    path = work / (name + '.bin')
                    if op == 'fset':
                        inst = (0x58 << 56) | 4 | (1 << 8) | (7 << 16) | (255 << 20) | (7 << 39) | (2 << 48) | (int(ftz) << 55)
                    else:
                        inst = (0x5ba << 52) | 4 | (1 << 8) | (7 << 16) | (255 << 20) | (1 << 39) | (2 << 48) | (int(ftz) << 47)
                    path.write_bytes(code(0xf0c8000000070000 | (0x21 << 20) | 1, inst,
                                          0xef5c000000070000 | 4 | (255 << 8) | (12 << 20), EXIT))
                    jobs.append(dict(key=name,stage='cs',code=str(path),tex={},img={},attr={},fout={},local=[32,1,1],debug=True,shared=512))
            # FMNMX with live register operands: signed-zero ordering needs
            # an integer tie-break, not the host's choice of zero sign.
            for take_min in (False, True):
                name = f'fmnmx_{int(take_min)}'
                path = work / (name + '.bin')
                inst = (0x5c60 << 48) | 4 | (1 << 8) | (7 << 16) | (2 << 20) | (7 << 39)
                if not take_min:
                    inst |= 1 << 42
                path.write_bytes(code(0xf0c8000000070000 | (0x21 << 20) | 1,
                                      0xf0c8000000070000 | (0x22 << 20) | 2,
                                      inst, 0xef5c000000070000 | 4 | 255 << 8 | 12 << 20, EXIT))
                jobs.append(dict(key=name,stage='cs',code=str(path),tex={},img={},attr={},fout={},local=[8,4,1],debug=True,shared=512))
            # Maxwell TXQ.DIMENSIONS writes width and height from a single
            # binding. Keep both live with two stores. RZ means constant LOD 0,
            # S2R provides a dynamic LOD that must not enter the size cache.
            for dynamic in (0, 1):
                name = f'txq_{dynamic}'
                path = work / (name + '.bin')
                txq = (int('1101111101001', 2) << 51) | (3 << 31) | (1 << 22) | (7 << 16)
                store = 0xef5c000000070000 | (255 << 8)
                path.write_bytes(code(0xf0c8000000070000 | (0x21 << 20) | 1,
                                      txq | ((1 if dynamic else 255) << 8) | 4,
                                      store | 4, store | (4 << 20) | 5, EXIT))
                jobs.append(dict(key=name,stage='cs',code=str(path),tex={'0':'2d'},img={},
                                 attr={},fout={},local=[32,1,1],debug=True,shared=512))
            manifest = work / 'jobs.json'
            manifest.write_text(json.dumps(jobs))
            out = work / 'out'
            r = subprocess.run(['dotnet',str(build/'dmsh_xlate.dll'),str(manifest),str(out)],
                               capture_output=True,text=True,timeout=90)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
            for job in jobs:
                name = job['key']
                spv = out/(name+'.spv')
                self.assertTrue(spv.is_file(),name)
                notes = json.loads((out/(name+'.res.json')).read_text())['notes']
                self.assertFalse(any('Prmt' in note and 'not implemented' in note for note in notes),notes)
                self.assertEqual(spv.read_bytes()[:4],b'\x03\x02\x23\x07')
                if validator := shutil.which('spirv-val'):
                    subprocess.run([validator,'--target-env','vulkan1.3',str(spv)],check=True)
            for dynamic in (0, 1):
                raw = (out / f'txq_{dynamic}.spv').read_bytes()
                words = struct.unpack(f'<{len(raw)//4}I', raw)
                queries = set()
                components = set()
                i = 5
                while i < len(words):
                    count, op = words[i] >> 16, words[i] & 0xffff
                    self.assertGreater(count, 0)
                    if op == 103:  # OpImageQuerySizeLod
                        queries.add(words[i+2])
                    if op == 81 and words[i+3] in queries:  # OpCompositeExtract
                        components.add(words[i+4])
                    i += count
                self.assertEqual(len(queries), 2 if dynamic else 1, dynamic)
                self.assertEqual(components, {0, 1})
            # Check the actual generated constant, not just successful translation.
            raw = (out / 'variable_rate.spv').read_bytes()
            words = struct.unpack(f'<{len(raw)//4}I', raw)
            literals = []
            i = 5
            while i < len(words):
                count, opcode = words[i] >> 16, words[i] & 0xffff
                self.assertGreater(count, 0)
                if opcode == 43 and count == 4:  # OpConstant
                    literals.append(words[i+3])
                i += count
            self.assertIn(0x00010100, literals)
            raw = (out / 'sample_index.spv').read_bytes()
            words = struct.unpack(f'<{len(raw)//4}I', raw)
            capabilities, builtins = [], []
            i = 5
            while i < len(words):
                count, opcode = words[i] >> 16, words[i] & 0xffff
                self.assertGreater(count, 0)
                if opcode == 17 and count == 2: capabilities.append(words[i+1])
                if opcode == 71 and count == 4 and words[i+2] == 11: builtins.append(words[i+3])
                i += count
            self.assertIn(35, capabilities) # SampleRateShading
            self.assertIn(18, builtins) # BuiltIn SampleId
            notes = json.loads((out/'sample_index.res.json').read_text())['notes']
            self.assertFalse(any('Pixld' in note and 'not implemented' in note for note in notes), notes)
            for op in ('fset', 'fcmp'):
                for ftz in (0, 1):
                    raw = (out / f'{op}_{ftz}.spv').read_bytes()
                    words = struct.unpack(f'<{len(raw)//4}I', raw)
                    literals, opcodes = [], []
                    i = 5
                    while i < len(words):
                        count, opcode = words[i] >> 16, words[i] & 0xffff
                        self.assertGreater(count, 0)
                        opcodes.append(opcode)
                        if opcode == 43 and count == 4: literals.append(words[i+3])
                        i += count
                    self.assertEqual(bool({0x00800000, 0x007fffff}.intersection(literals)), bool(ftz), (op, ftz))
                    if ftz:
                        self.assertIn(199, opcodes)  # OpBitwiseAnd
                        self.assertTrue(176 in opcodes or 178 in opcodes, (op, opcodes)) # unsigned comparison
            for take_min in (0, 1):
                raw = (out / f'fmnmx_{take_min}.spv').read_bytes()
                words = struct.unpack(f'<{len(raw)//4}I', raw)
                opcodes = []
                i = 5
                while i < len(words):
                    count, opcode = words[i] >> 16, words[i] & 0xffff
                    self.assertGreater(count, 0)
                    opcodes.append(opcode)
                    i += count
                self.assertIn(196, opcodes) # OpShiftLeftLogical: classify signed zeros
                self.assertIn(197 if take_min else 199, opcodes) # OR for min, AND for max
            jobs[0]['key'] = 'reserved'
            bad = work/'reserved.bin'
            bad.write_bytes(code(prmt('r',7),EXIT))
            jobs[0]['code'] = str(bad)
            manifest.write_text(json.dumps(jobs[:1]))
            r = subprocess.run(['dotnet',str(build/'dmsh_xlate.dll'),str(manifest),str(out)],capture_output=True,text=True,timeout=30)
            self.assertNotEqual(r.returncode,0,r.stdout+r.stderr)
            self.assertFalse((out/'reserved.spv').exists())
