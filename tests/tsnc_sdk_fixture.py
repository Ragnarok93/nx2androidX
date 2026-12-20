"""Fetch Intel's pinned LFS fixture for interoperability testing only."""
from hashlib import sha256
from pathlib import Path
from struct import unpack_from
from urllib.request import urlopen
import sys

REV = '36d994ae983f498a7c32dc63e65a80ea7866103b'
SHA = '8cf1732b23e9d5177db2e410aa1a9d79485ef417858e433c4abd2cfa88eca3fd'
SIZE = 27965817


def fetch(path):
    url = f'https://media.githubusercontent.com/media/intel/tsnc/{REV}/tests/data/test2.tsnc'
    with urlopen(url, timeout=60) as response:
        data = response.read(SIZE+1)
    if len(data) != SIZE or sha256(data).hexdigest() != SHA:
        raise ValueError('Intel test2.tsnc did not match the pinned LFS object')
    version = data[4]
    network, count, *offsets = unpack_from('<QI4Q', data, 13 if version == 2 else 5)
    layers, half, activation = unpack_from('<IBB', data, network)
    print('TSNC', version, 'offset', network, 'layers', layers, 'half', half, 'activation', activation)
    pos = network + 6
    for _ in range(layers):
        out, inp = unpack_from('<II', data, pos)
        pos += 8
        nw, nb = inp*out, out
        if version == 2:
            nw, nb = unpack_from('<II', data, pos)
            pos += 8
        print('Layer', inp, out, nw, nb)
        pos += (nw+nb)*(2 if half else 4)
    for offset in offsets:
        print('BC1 surface', offset, unpack_from('<IIIIIBB', data, offset))
    path.write_bytes(data)


if __name__ == '__main__':
    fetch(Path(sys.argv[1]))
