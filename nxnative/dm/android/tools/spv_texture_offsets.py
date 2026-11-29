"""Conservative subset of the pinned upstream texture-offset lowering.

Fold only constant-proven signed-four-bit sample offsets. Unlike the donor's
full dynamic expansion, this adds no sampling instructions or control flow.
Runtime offsets are left unchanged until a derivative-correct, bounded design
has been validated; this pass is not general Vulkan dynamic-offset support.
"""
import struct

from spv_builder import instruction
from spv_module import decode, opcode


def lower(data):
    header, code = decode(data)
    samples = [(x, 6 if opcode(x) in (89, 90, 93, 94) else 5)
               for x in code if 87 <= opcode(x) <= 94]
    samples = [(x, at) for x, at in samples if len(x) > at and x[at] & 16]
    if not samples:
        return data
    types = {x[1]: x for x in code if opcode(x) in (21, 23)}

    def width(ty):
        shape = types.get(ty, ())
        if shape and opcode(shape) == 21 and shape[2:] == (32, 1):
            return 1
        if shape and opcode(shape) == 23 and 2 <= shape[3] <= 3:
            scalar = types.get(shape[2], ())
            if scalar and opcode(scalar) == 21 and scalar[2:] == (32, 1):
                return shape[3]
        return 0

    # Each fact is (type, signed components, existing literal ID, constituent
    # IDs). Track only SSA constants/copies/constructs; never infer a value
    # from a local store, specialization constant, phi or arbitrary operation.
    facts = {}
    for x in code:
        op = opcode(x)
        if op not in (43, 44, 46, 80, 83):
            continue
        ty, key = x[1:3]
        n = width(ty)
        if not n:
            continue
        if op == 43 and n == 1 and len(x) == 4:
            v = x[3] - (1 << 32) if x[3] & (1 << 31) else x[3]
            facts[key] = (ty, (v,), key, ())
        elif op == 46 and len(x) == 3:
            facts[key] = (ty, (0,) * n, key, ())
        elif op == 83 and len(x) == 4:
            fact = facts.get(x[3])
            if fact and fact[0] == ty:
                facts[key] = fact
        elif op in (44, 80) and n > 1 and len(x) == n + 3:
            parts = [facts.get(v) for v in x[3:]]
            if all(p and p[0] == types[ty][2] and p[2] is not None for p in parts):
                # OpConstantComposite must already name literal constituents.
                if op == 44 and tuple(p[2] for p in parts) != x[3:]:
                    continue
                facts[key] = (ty, tuple(p[1][0] for p in parts), key if op == 44 else None,
                              tuple(p[2] for p in parts))

    declarations, replacements, created = [], {}, {}
    next_id = header[3]
    for x, at in samples:
        mask = x[at]
        offset_at = at + 1 + bool(mask & 1) + bool(mask & 2) + 2 * bool(mask & 4)
        if mask & 0x28 or offset_at >= len(x):
            continue
        fact = facts.get(x[offset_at])
        if not fact or any(not -8 <= v <= 7 for v in fact[1]):
            continue
        ty, _, literal, constituents = fact
        if literal is None:
            key = ty, constituents
            if key not in created:
                created[key] = next_id
                next_id += 1
                declarations.append(instruction(44, ty, created[key], *constituents))
            literal = created[key]
        replacement = list(x)
        replacement[at] = mask & ~16 | 8
        replacement[offset_at] = literal
        replacements[x[2]] = replacement
    if not replacements:
        return data
    words = list(header)
    words[3] = next_id
    for x in code:
        if declarations and opcode(x) == 54:
            for declaration in declarations:
                words.extend(declaration)
            declarations.clear()
        words.extend(replacements.get(x[2], x) if 87 <= opcode(x) <= 94 else x)
    if declarations:
        raise ValueError('texture offset module has no function section')
    return struct.pack(f'<{len(words)}I', *words)
