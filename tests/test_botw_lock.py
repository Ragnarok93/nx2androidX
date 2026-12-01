import struct
import unittest
from porter.botw_lock import lock_cuts, reviewed_cuts, BUILD


def loop(x=0, rt=9, rn=23, value=8, status=9, fence=0xd503201f):
    return struct.pack('<5I', 0x885f7c00 | x<<30 | rn<<5 | rt,
                       0x35000000 | x<<31 | 0x7ffff<<5 | rt,
                       0x88007c00 | x<<30 | status<<16 | rn<<5 | value,
                       0x35000000 | 0x7fffd<<5 | status, fence)


class BotwLockTest(unittest.TestCase):
    def test_acquire_w_and_x(self):
        for x in (0, 1):
            data = loop(x)
            cuts = lock_cuts(data, [(0, len(data))])
            self.assertEqual(len(cuts), 1)
            off, before, after, _ = cuts[0]
            self.assertEqual(off, 0)
            self.assertEqual(bytes.fromhex(before), data[:4])
            self.assertEqual(int.from_bytes(bytes.fromhex(after), 'little'),
                             int.from_bytes(data[:4], 'little') | 0x8000)

    def test_reject_nonlocks_and_fenced(self):
        for data in (loop(value=31), loop(rt=31), loop(rt=8), loop(rn=9),
                     loop(status=8), loop(fence=0xd5033bbf), loop(fence=0xd50339bf)):
            self.assertEqual(lock_cuts(data, [(0, len(data))]), [])
        for index, mask in ((0, 0x8000), (1, 0x20), (2, 0x20), (2, 0x8000), (3, 0x20)):
            words = list(struct.unpack('<5I', loop()))
            words[index] ^= mask
            self.assertEqual(lock_cuts(struct.pack('<5I', *words), [(0,20)]), [])

    def test_code_ranges(self):
        data = loop() + loop()
        self.assertEqual([c[0] for c in lock_cuts(data, [(20,40)])], [20])
        self.assertEqual(lock_cuts(data, [(0,12)]), [])
        with self.assertRaises(ValueError): lock_cuts(data, [(0,44)])

    def test_exact_build_and_two_known_queue_sites(self):
        offsets = (0x13a0068, 0x13a0784)
        data = bytearray(offsets[-1]+20)
        for off in offsets: data[off:off+20] = loop()
        ranges = [(off,off+20) for off in offsets]
        self.assertEqual([c[0] for c in reviewed_cuts(BUILD, data, ranges)], list(offsets))
        self.assertEqual(reviewed_cuts('other', data, ranges), [])
        with self.assertRaises(ValueError): reviewed_cuts(BUILD, data, ranges[:1])
