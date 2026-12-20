"""Generate both canonical TSNC encodings independently of the C parser."""
from pathlib import Path
from struct import pack, pack_into
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def bundle(version, half):
    data = bytearray(b'TSNC' + bytes([version]) + bytes(8 if version == 2 else 0))
    table = len(data)+12
    data += pack('<QI4Q', len(data)+44, 4, 0, 0, 0, 0)
    data += pack('<IBB', 3, half, 0)
    for inp, out in [(12,32), (32,32), (32,9)]:
        data += pack('<II', out, inp)
        count = inp*out+out
        if version == 2:
            data += pack('<II', inp*out, out+3)
            count += 3
        data += pack('<'+str(count)+('e' if half else 'f'), *[i/1024 for i in range(count)])
    for k in range(4):
        pack_into('<Q', data, table+k*8, len(data))
        data += pack('<IIIIIBB', 9, 5, 4, 0, 0, 0, 0)
        data += bytes([k])*72
    return data


class Bundle(unittest.TestCase):
    def test_versions_and_rejection(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'check'
            subprocess.run(['cc','-Wall','-Wextra','-Werror','-std=c11','-I',
                            str(ROOT/'nxnative/dm/android'),str(ROOT/'tests/tsnc_bundle_check.c'),
                            '-lm','-o',str(exe)],check=True)
            path = Path(tmp)/'data.tsnc'

            def check(data, valid):
                path.write_bytes(data)
                r = subprocess.run([exe,path],capture_output=True)
                self.assertEqual(r.returncode, 0 if valid else 1, r.stderr)

            for version in (1,2):
                for half in (0,1):
                    data = bundle(version,half)
                    check(data,True)
                    for size in (0,4,48,61,100,len(data)-1):
                        check(data[:size],False)
                    check(data+b'x',False)
            for offset in (0,4,13,21,25,57,61,62,63,67,71,75,79,len(data)-94,
                           len(data)-90,len(data)-86,len(data)-74):
                damaged = data.copy()
                damaged[offset:offset+4] = b'\xff'*4
                check(damaged,False)
