#!/usr/bin/env python3
"""List candidate Arm64EC layout witnesses for human review; does not silently select offsets.

A candidate is an instruction of a method in the class's own vtable (or of a named function of the class) that reaches
the member through 'this'. The method's address and the way from 'this' are printed, so the reviewer can check both.
"""
import json
import sys
from pathlib import Path
from windows_abi_arm64ec import Image, add, branch, copy, decoded, mangled, memory, pair, written


def candidates(image, functions, field, value, extra=()):
    base = field.rsplit('::', 1)[0]
    where = {a: k for k, a in functions.items() if k.startswith(base + '::')}
    for vt in image.vtables():
        if vt['offset'] == 0 and vt['name'] == mangled(base):
            for n, slot in enumerate(vt['slots']):
                where.setdefault(slot, f'{decoded(vt["name"])} slot {n}')
    out = []
    for fn, name in list(where.items()) + [(a, 'given') for a in extra]:
        if not image.is_arm(fn):
            continue
        # 'this' and copies or member addresses derived from it: register -> offset from 'this'
        known, (_, end) = {0: 0}, image.function(fn)
        for at in range(fn, end, 4):
            w = image.word(at)
            m, p, a, c = memory(w), pair(w), add(w), copy(w)
            hit = None
            if m and known.get(m[0], None) is not None and known[m[0]] + m[2] == value:
                hit = ('a64.mem', m[3], 'store' if m[4] else 'load', known[m[0]])
            elif p and p[0] in known:
                for second in (0, 1):
                    if known[p[0]] + p[3] + second * p[4] == value:
                        hit = ('a64.pair', p[4], 'store' if p[5] else 'load', known[p[0]])
            elif a and a[0] in known and a[0] != 31 and known[a[0]] + a[2] == value and value:
                hit = ('a64.add', 0, 'address', known[a[0]])
            if hit:
                out.append({'instruction': at, 'function': fn, 'where': name, 'decode': hit[0], 'bytes': hit[1],
                            'kind': hit[2], 'add': hit[3], 'length': end - fn})
            reg, next_value = written(w), None
            if c and c[0] in known:
                next_value = known[c[0]]
            elif a and a[0] in known and a[0] != 31:
                next_value = known[a[0]] + a[2]
            if reg is not None:
                known.pop(reg, None)
            if p and not p[5]:
                known.pop(p[2], None)
            if next_value is not None:
                known[reg] = next_value
            if w & 0xFC000000 == 0x94000000 or w & 0xFFFFFC1F == 0xD63F0000:
                for r in range(18):
                    known.pop(r, None)
            elif branch(w) is not None:
                break  # what follows is reached from elsewhere
    return sorted(out, key=lambda v: v['length'])


if __name__ == '__main__':
    image = Image(sys.argv[1])
    root = Path(__file__).resolve().parents[3]
    ref = json.loads(Path(__file__).with_name('windows_abi_reference.json').read_text(encoding='utf-8'))
    out = {}
    for name, value in ref['fields'].items():
        if name.endswith('Size') or name.endswith('::size'):
            continue
        out[name] = candidates(image, ref['arm64ec']['functions'], name, value)
        print(f'{name} = {value}: {len(out[name])}')
        for c in out[name][:4]:
            print(f"   {c['instruction']:#x} {c['decode']} {c['bytes']} {c['kind']} add={c['add']} in {c['where']} ({c['function']:#x}, {c['length']} bytes)")
    (root / 'build').mkdir(exist_ok=True)
    (root / 'build/windows-arm64ec-field-candidates.json').write_text(json.dumps(out, indent=2), encoding='utf-8')
