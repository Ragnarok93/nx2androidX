"""Execute Android rewrite stubs against the loader layout. No game binaries.

The disassembly checks need the regular porter dependencies. Install unicorn
2.x for full AArch64 execution on a non-Android host.
"""
import ast
from itertools import combinations
from pathlib import Path
import re
import struct
import sys
import unittest

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
try:
    import unicorn as uc
    from unicorn import arm64_const as arm
except ImportError:
    uc = None

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'
sys.path.insert(0, str(DM/'tools'))
import nso_asm as asm

PATCH, SITE, TP, BLOCK, SP, GATE = 0x10000, 0x20000, 0x30000, 0x40000, 0x51000, 0x60000
MD = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
MD.detail = True
source = DM / 'tools/patch_nso.py'
tree = ast.parse(source.read_text())
functions = [n for n in tree.body if isinstance(n, ast.FunctionDef)]
code = compile(ast.Module(body=functions, type_ignores=[]), str(source), 'exec')


def make(name, words, *args):
    env = dict(vars(asm), md=MD, patch=bytearray(), gates=[], fix=[], struct=struct, re=re,
               combinations=combinations, PATCH_OFF=PATCH, TARGET='android',
               KEY_INDEX=dict(K18=0, KTLS=1, KTLR=2, KGATE=3), TLS_SLOT_APP=2)
    exec(code, env)
    instructions = list(MD.disasm(struct.pack('<'+'I'*len(words), *words), SITE))
    assert len(instructions) == len(words)
    env[name](instructions if name == 'site_window' else instructions[0], *args)
    return bytes(env['patch']), env['gates']


def dis(blob):
    return list(MD.disasm(blob, PATCH))


# ldaxr w18,[x5], cbz w18,store, clrex, b end, stlxr w6,w7,[x5], cbnz w6,retry
WINDOW = [0x885ffcb2, 0x34000072, 0xd5033f5f, asm.B(SITE+12, SITE+24),
          0x8806fca7, asm.CBNZW(6, SITE+20, SITE)]
TARGETS = [SITE+64, SITE+512, SITE+1024]


class SlotCode(unittest.TestCase):
    def test_hot_path_lengths_and_no_key_page_reads(self):
        cases = [('site_sysreg_read', [asm.MRS_TPIDR(7)], ['KTLS'], 4),
                 ('site_sysreg_read', [asm.MRS_TPIDRRO(18)], ['KTLR'], 7),
                 ('site_tpidr_write', [0xd51bd04a], [], 6),
                 ('site_plain', [asm.MOVX(7,18)], [], 4),
                 ('site_plain', [asm.MOVX(18,7)], [], 6),
                 ('site_plain', [asm.ADDI(18,18,7)], [], 8),
                 ('site_gate', [0xd4000001], ['svc', 18], 7)]
        for name, words, args, count in cases:
            blob, _ = make(name, words, *args)
            ops = dis(blob)
            self.assertEqual(len(ops), count, name)
            self.assertEqual(sum(i.mnemonic == 'mrs' for i in ops), 1)
            for i in ops:
                self.assertNotRegex(i.op_str, r'\b[wx]18\b')
                self.assertNotEqual(i.mnemonic, 'adrp')

    def test_gate_receipts(self):
        for kind in ('cntpct', 'cntvct', 'svc'):
            for n in range(32):
                blob, [(ret, k, arg, orig)] = make('site_gate', [asm.NOP], kind, n)
                expected = 0 if kind != 'svc' and n in (18, 29, 30, 31) else n
                self.assertEqual((k, arg, orig), (kind, expected, SITE))
                self.assertEqual(dis(blob)[(ret-PATCH)//4].mnemonic, 'ldp')

    def test_exclusive_fallthrough(self):
        ops = dis(make('site_window', WINDOW)[0])
        load = next(i for i,o in enumerate(ops) if o.mnemonic == 'ldaxr')
        landing = ops[load + len(WINDOW)]
        self.assertEqual(ops[load+3].operands[-1].imm, landing.address)
        self.assertEqual(ops[load+5].operands[-1].imm, ops[load].address)
        self.assertEqual(landing.mnemonic, 'str')
        self.assertEqual(landing.operands[1].mem.disp, 8)


@unittest.skipUnless(uc, 'optional AArch64 execution requires unicorn')
class Execution(unittest.TestCase):
    def check_stub(self, stub, *, slot=0x123456789abcdef0, changes=None, stop=SITE+4,
                   memory=3, expected_memory=None):
        blob, gates = stub
        cpu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        for page in (PATCH, SITE, TP, BLOCK, SP-4096, GATE):
            cpu.mem_map(page, 4096)
        cpu.mem_write(PATCH, blob)
        cpu.mem_write(TP+16, struct.pack('<Q', BLOCK))
        slots = [0, slot, 0xcafe, 0xdead, GATE]
        cpu.mem_write(BLOCK, struct.pack('<5Q', *slots))
        cpu.mem_write(BLOCK+128, struct.pack('<I', memory))
        regs = [getattr(arm, f'UC_ARM64_REG_X{i}') for i in range(31)]
        values = [0x123400000000+i for i in range(31)]
        values[5], values[7] = BLOCK+128, 77
        for r,v in zip(regs, values):
            cpu.reg_write(r,v)
        cpu.reg_write(arm.UC_ARM64_REG_TPIDR_EL0, TP)
        cpu.reg_write(arm.UC_ARM64_REG_SP, SP)
        cpu.reg_write(arm.UC_ARM64_REG_NZCV, 0x90000000)
        if gates:
            [(ret,kind,arg,_)] = gates
            # Return a recognizable tick in the register seen by entry.S.
            self.assertNotIn(arg, (18,29,30,31))
            cpu.mem_write(GATE, struct.pack('<II', 0xd2800000 | (42<<5) | arg, 0xd65f03c0))
        cpu.emu_start(PATCH, stop, count=100)
        self.assertEqual(cpu.reg_read(arm.UC_ARM64_REG_PC), stop)
        self.assertEqual(cpu.reg_read(arm.UC_ARM64_REG_SP), SP)
        self.assertEqual(cpu.reg_read(arm.UC_ARM64_REG_NZCV), 0x90000000)
        for dst, value in (changes or {}).items():
            if dst == 'K18': slots[1] = value
            elif dst == 'KTLS': slots[2] = value
            else: values[dst] = value
        self.assertEqual([cpu.reg_read(r) for r in regs], values)
        self.assertEqual(struct.unpack('<5Q', cpu.mem_read(BLOCK, 40)), tuple(slots))
        self.assertEqual(struct.unpack('<I', cpu.mem_read(BLOCK+128,4))[0],
                         memory if expected_memory is None else expected_memory)

    def test_all_counter_destinations(self):
        for n in range(32):
            for kind in ('cntpct', 'cntvct'):
                self.check_stub(make('site_gate', [asm.NOP], kind, n),
                                changes={} if n==31 else {'K18' if n==18 else n:42})

    def test_moves_and_mixed_width(self):
        for n in range(31):
            if n==18: continue
            for width, mask in [(32,0x7fffffff),(64,0xffffffff)]:
                val = {5: BLOCK+128, 7: 77}.get(n, 0x123400000000+n)
                self.check_stub(make('site_plain', [asm.MOVX(n,18)&mask]),
                                changes={n:0x123456789abcdef0 % (1<<width)})
                self.check_stub(make('site_plain', [asm.MOVX(18,n)&mask]),
                                changes={'K18':val % (1<<width)})
        self.check_stub(make('site_sysreg_read', [asm.MRS_TPIDR(31)], 'KTLS'))
        self.check_stub(make('site_tpidr_write', [0xd51bd05f]), changes={'KTLS':0})

    def test_table_flags_and_exclusive_exits(self):
        table = make('site_br_tab', [asm.BR(18)], TARGETS)
        for target in TARGETS:
            self.check_stub(table, slot=target, stop=target)
        window = make('site_window', WINDOW)
        self.check_stub(window, stop=SITE+24, memory=3, changes={'K18':3})
        self.check_stub(window, stop=SITE+24, memory=0, changes={'K18':0,6:0}, expected_memory=77)
