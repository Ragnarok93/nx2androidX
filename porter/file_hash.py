"""Stream file hashes with bounded storage and parallel work."""
import hashlib
from concurrent.futures import ThreadPoolExecutor
from itertools import islice

CHUNK_BYTES = 1 << 20
HASH_WORKERS = 4


def file_hexdigest(path, algorithm):
    digest = hashlib.new(algorithm)
    with open(path, 'rb') as stream:
        while chunk := stream.read(CHUNK_BYTES):
            digest.update(chunk)
    return digest.hexdigest()


def file_hexdigests(items, algorithm):
    """Yield (key, digest) pairs in input order from (key, path) items."""
    def calculate(item):
        key, path = item
        return key, file_hexdigest(path, algorithm)

    pending = iter(items)
    first = tuple(islice(pending, HASH_WORKERS))
    if len(first) <= 1:
        yield from map(calculate, first)
        return
    with ThreadPoolExecutor(max_workers=HASH_WORKERS) as pool:
        yield from pool.map(calculate, first)
        while batch := tuple(islice(pending, 64)):
            yield from pool.map(calculate, batch)
