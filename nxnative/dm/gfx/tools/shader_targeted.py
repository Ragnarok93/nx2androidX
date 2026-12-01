"""Version-scoped RomFS scan hints, never a substitute for shader-table validation."""
from pathlib import Path

TOTK_TITLE = '0100F2C0115B6000'
TOTK_BUILD = bytes.fromhex('277178b7dba1b6d4949a84778d4abc58')


def targeted_sources(root, main, evidence, title):
    """Return canonical ordered (path, label) pairs or None for a full scan."""
    if title != TOTK_TITLE:
        return None
    try:
        with open(main, 'rb') as f:
            head = f.read(0x50)
        if head[:4] != b'NSO0' or head[0x40:0x50] != TOTK_BUILD:
            return None
        root = Path(root)
        base = root.resolve(strict=True)
        paths = set()
        for label in Path(evidence).read_text(encoding='utf-8').splitlines():
            if not label or label.startswith('#'):
                continue
            parts = label.split('/')
            if (any(p in ('', '.', '..') for p in parts) or '\\' in label or
                    ':' in label or '\x00' in label or label in paths):
                return None
            path = root.joinpath(*parts)
            if not path.is_file() or not path.resolve(strict=True).is_relative_to(base):
                return None
            paths.add(label)
        if not paths:
            return None
        return [(str(root.joinpath(*label.split('/'))), label) for label in sorted(paths)]
    except (OSError, UnicodeError, ValueError):
        return None
