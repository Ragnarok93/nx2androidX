"""Historical generated-profile identities with identical inactive defaults."""
import hashlib

# Each group was added together. Only a complete, inactive suffix of
# schema additions may be removed to reproduce an older header's hash.
ADDED_DEFINES = (
    (('DM_GAME_TEX_CPU_UNCACHED', '0'),),
    (('DM_GAME_FPS_CEILING', '0'),),
    (('DM_GAME_SHADER_KEY_SKIP_OFF', '0x0'), ('DM_GAME_SHADER_KEY_SKIP_LEN', '0x0')),
)


def older_hashes(header):
    """Return (removed define names, historical SHA-256) for safe default-only migrations."""
    lines, out, names = header.splitlines(keepends=True), [], []
    for group in reversed(ADDED_DEFINES):
        drop = {f'#define {n} {v}'.encode() for n, v in group}
        if not all(sum(ln.strip() == d for ln in lines) == 1 for d in drop):
            break
        lines = [ln for ln in lines if ln.strip() not in drop]
        names = [n for n, _ in group] + names
        out.append((names, hashlib.sha256(b''.join(lines)).hexdigest()))
    return out
