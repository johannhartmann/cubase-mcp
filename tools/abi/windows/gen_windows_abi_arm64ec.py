#!/usr/bin/env python3
"""Generate relocation-independent Arm64EC code evidence from a local reference PE. Called by gen_windows_abi.py.

The reference locations in windows_abi_reference.json are offline input, never a runtime lookup table. Every pattern is
unique in the reference image, or names what else has to agree (the vtables it installs, or equal operands). Operands
are described by the instructions that hold them ("decode"); source/arm64_operands.h reads them from the running image.
"""
import hashlib
import json
from windows_abi_arm64ec import Image, add, adrp, branch, decoded, low, mangled, memory, move, pair

WINDOWS = [(6, 8), (12, 12), (24, 16), (40, 24)]  # instructions before and after an operand


def encoded(data, mask):
    return {'bytes': bytes(b & m for b, m in zip(data, mask)).hex(), 'mask': mask.hex()}


def own_base(vt):
    return next(decoded(n) for n, d in vt['bases'] if d == vt['offset'])


def vtable_refs(image, first, last):
    """the vtables a stretch of code names: constructors and factories can differ in nothing else"""
    vts = {v['rva']: v for v in image.vtables()}
    out = []
    for at in range(first, last, 4):
        use = image.page_use(at) if adrp(image.word(at)) else None
        if use and use[0] < last and use[1] in vts:
            vt = vts[use[1]]
            out.append(({'decode': 'a64.page', 'at': at - first, 'low': use[0] - first, 'type': decoded(vt['name']), 'base': own_base(vt)}, use[1]))
    return out


def page_target(image, at, low_at):
    page = adrp(image.word(at))
    offset = low(image.word(low_at), page[0]) if page else None
    return (at & ~0xFFF) + page[1] + offset if offset is not None else None


def value_of(image, at, decode, second=False):
    w = image.word(at)
    if decode == 'a64.branch':
        return at + branch(w) if branch(w) is not None else None
    if decode == 'a64.pair':
        p = pair(w)
        return p[3] + (p[4] if second else 0) if p else None
    found = {'a64.mem': memory, 'a64.add': add, 'a64.mov': move}[decode](w)
    return found[2] if found and decode != 'a64.mov' else found[1] if found else None


CAPTURE = {'a64.branch': 0xFC000000, 'a64.mem': 0xFFC003FF, 'a64.pair': 0xFFC07FFF, 'a64.add': 0xFFC003FF, 'a64.mov': 0xFFE0001F}


def context(image, at, decode, low_at=None, second=False):
    """evidence for the operand at 'at' from the code around it"""
    begin, end = image.function(at)
    for before, after in WINDOWS:
        first = max(begin, at - 4 * before)
        last = min(end, (low_at or at) + 4 * (after + 1))
        data, mask = image.slice(begin, end, first, last)
        mask = bytearray(mask)
        if decode != 'a64.page':
            capture = CAPTURE[decode]
            if decode == 'a64.mem' and image.word(at) & 0x3B000000 == 0x38000000:
                capture = 0xFFE00FFF
            word = int.from_bytes(mask[at - first:at - first + 4], 'little') & capture
            mask[at - first:at - first + 4] = word.to_bytes(4, 'little')
        hits, refs = image.matches(data, bytes(mask)), []
        if len(hits) > 1:
            for ref, target in vtable_refs(image, first, last):
                refs.append(ref)
                hits = [h for h in hits if page_target(image, h + ref['at'], h + ref['low']) == target]
        if decode == 'a64.page':
            values = {page_target(image, h + at - first, h + low_at - first) for h in hits}
        else:
            values = {value_of(image, h + at - first, decode, second) for h in hits}
        layout = decode not in ('a64.page', 'a64.branch')
        if hits == [first] or (layout and first in hits and len(hits) <= 16 and len(values) == 1):
            row = {**encoded(data, bytes(mask)), 'decode': decode, 'at': at - first, 'consensus': len(hits) > 1, 'refs': refs}
            if low_at is not None:
                row['low'] = low_at - first
            if second:
                row['second'] = True
            return row
    return None


def code_pattern(image, addr):
    for limit in (64, 128, 256):
        data, mask = image.pattern(addr, limit)
        if len(data) >= 16 and image.matches(data, mask) == [addr]:
            return {**encoded(data, mask), 'kind': 'address', 'add': 0}
    refs = vtable_refs(image, addr, addr + len(data))
    if refs:
        found = [h for h in image.matches(data, mask)
                 if all(page_target(image, h + r['at'], h + r['low']) == t for r, t in refs)]
        if found == [addr]:
            return {**encoded(data, mask), 'kind': 'address', 'add': 0, 'refs': [r for r, _ in refs]}
    # A jump stub looks like any other: check the code it leads to.
    body, jumps = addr, 0
    while jumps < 4 and image.word(body) & 0xFC000000 == 0x14000000:
        body, jumps = body + branch(image.word(body)), jumps + 1
    for at in image.calls(addr):
        row = context(image, at, 'a64.branch')
        if row:
            row.update(kind='relative', target=encoded(*image.pattern(body, 48)))
            if jumps:
                row['jumps'] = jumps
            return row
    for at, low_at in image.page_uses(addr):
        row = context(image, at, 'a64.page', low_at)
        if row:
            row.update(kind='relative', target=encoded(*image.pattern(body, 48)))
            if jumps:
                row['jumps'] = jumps
            return row
    for vt in image.vtables():
        if addr not in vt['slots']:
            continue
        slot, own = vt['slots'].index(addr), encoded(*image.pattern(addr, 64))
        near = [encoded(*image.pattern(s, 64)) for s in vt['slots'][max(0, slot - 24):slot + 25] if image.is_arm(s)]
        if near.count(own) == 1:
            return {'kind': 'vtable', 'type': decoded(vt['name']), 'base': own_base(vt), 'slot': slot, 'pattern': own}
    raise ValueError(f'Cannot uniquely recognize code at {addr:x}')


def data_pattern(image, addr):
    for at, low_at in image.page_uses(addr):
        row = context(image, at, 'a64.page', low_at)
        if row:
            return {**row, 'kind': 'relative'}
    raise ValueError(f'Cannot uniquely recognize data reference to {addr:x}')


def methods(image, ref):
    specs = {k: (k.rsplit('::', 1)[0], v['slot']) for k, v in ref['methods'].items()}
    specs.update({k: (k.rsplit('::', 1)[0], v) for k, v in ref['binding'].items()})
    specs.update({'MMidiPartEvent::node': ('MMidiPartEvent', 70), 'MTrackEvent::node': ('MTrackEvent', 70),
                  'MDataNode::timeFormat': ('MDataNode', 33), 'MDataNode::setTimeFormat': ('MDataNode', 34)})
    out, pool, index, skipped = {}, [], {}, []

    def fingerprint(fn):
        data, mask = image.pattern(fn, 64)
        key = bytes(b & m for b, m in zip(data, mask)), mask
        if key not in index:
            index[key] = len(pool)
            pool.append(encoded(data, mask))
        return index[key]

    def fits(fn, row):
        data, mask = bytes.fromhex(row['bytes']), bytes.fromhex(row['mask'])
        actual = image.at(fn, len(data))
        return len(actual) == len(data) and all(a & m == b for a, b, m in zip(actual, data, mask))

    for name, (base, slot) in specs.items():
        rows = []
        # The shared track-insertion path also asks the project root (MRoot) for its MTrackList.
        bases = [base] + (['MRoot'] if name == 'MTrackEvent::node' else [])
        for vt in image.vtables():
            slots = vt['slots']
            if vt['offset'] or slot >= len(slots) or not any((mangled(b), 0) in vt['bases'] for b in bases):
                continue
            if not image.is_arm(slots[slot]):
                skipped.append(f'{name} on {decoded(vt["name"])} (x64 code)')
                continue

            def occurrences(j, row, window=24):
                return [n for n in range(max(0, j - window), min(len(slots), j + window + 1)) if fits(slots[n], row)]

            own, anchors = fingerprint(slots[slot]), []
            for side in (range(slot - 1, max(0, slot - 24) - 1, -1), range(slot + 1, min(len(slots), slot + 25))):
                for j in side:
                    if not image.is_arm(slots[j]):
                        continue
                    row = encoded(*image.pattern(slots[j], 64))
                    if len(row['bytes']) >= 24 and 'ffffffff' in row['mask'] and occurrences(j, row) == [j]:
                        anchors.append([j - slot, fingerprint(slots[j])])
                        break
            if occurrences(slot, pool[own]) != [slot] and len(anchors) < 2:
                skipped.append(f'{name} on {decoded(vt["name"])} (ambiguous code)')
                continue
            rows.append({'type': decoded(vt['name']), 'slot': slot, 'pattern': own, 'anchors': anchors})
        if not rows:
            raise ValueError(f'No RTTI vtables for {name}')
        if name == 'MTrackEvent::node' and not any(r['type'] == 'Steinberg::MRoot' for r in rows):
            raise ValueError('Missing project-root node accessor used when inserting tracks')
        out[name] = rows
    return out, pool, skipped


def field_pattern(image, name, recipe):
    if 'sum' in recipe:
        return {'kind': 'sum', 'result': 'field', 'sum': recipe['sum']}
    row = context(image, recipe['instruction'], recipe['decode'], second=recipe.get('second', False))
    if not row:
        raise ValueError(f'No unique field witness for {name}')
    row.update(kind='value', result='field', add=recipe.get('add', 0))
    if 'subtract' in recipe:
        row['subtract'] = recipe['subtract']
    return row


def verify_fields(image, manifest, recipes, patterns):
    """Check every recipe against the reference layout before shipping evidence. The values are never emitted."""
    known = {}

    def value(name):
        if name not in known:
            recipe = recipes[name]
            if 'sum' in recipe:
                known[name] = sum(value(part) for part in recipe['sum'])
            else:
                known[name] = value_of(image, recipe['instruction'], recipe['decode'], recipe.get('second', False)) + recipe.get('add', 0)
                if 'subtract' in recipe:
                    known[name] -= value(recipe['subtract'])
        return known[name]

    for name, expected in manifest['fields'].items():
        if value(name) != expected:
            raise ValueError(f'Field discovery mismatch for {name}: {value(name)} != {expected}')
        if patterns[name]['result'] != 'field':
            raise ValueError(f'Wrong catalog kind for {name}')
    print(f'Verified {len(known)} reference layout expressions', flush=True)


def generate(path, manifest, output):
    image = Image(path)
    ref = {**manifest['arm64ec'], 'binding': manifest['binding']}
    # Layouts that only this architecture's reference records, as for x64 in gen_windows_abi.py.
    manifest = {**manifest, 'fields': {**manifest['fields'], **ref.get('fields', {})}}
    patterns, missing = {}, []
    for kind, table, find in (('code', 'functions', code_pattern), ('data', 'resources', data_pattern)):
        for name, addr in ref[table].items():
            try:
                patterns[name] = {**find(image, addr), 'result': kind}
            except ValueError as error:
                missing.append(f'{name}: {error}')
    for name, recipe in ref['call_recipes'].items():
        row = context(image, recipe['instruction'], 'a64.branch')
        if not row or value_of(image, recipe['instruction'], 'a64.branch') != ref['functions'][recipe['target']]:
            missing.append(f'{name}: no unique call witness')
            continue
        patterns[name] = {**row, 'kind': 'relative', 'result': 'code', 'target_id': recipe['target']}
    for name, recipe in ref['field_recipes'].items():
        try:
            patterns[name] = field_pattern(image, name, recipe)
        except ValueError as error:
            missing.append(str(error))
    missing += [f'{name}: no recipe' for name in manifest['fields'] if name not in ref['field_recipes']]
    if missing:
        raise ValueError('Missing evidence:\n  ' + '\n  '.join(missing))
    verify_fields(image, manifest, ref['field_recipes'], patterns)
    table, pool, skipped = methods(image, ref)
    for name in skipped:
        print('Left out:', name)
    kinds = [row.get('kind') for row in patterns.values()]
    print(f"{len(patterns)} patterns ({', '.join(f'{kinds.count(k)} {k}' for k in sorted(set(kinds)))}), {len(table)} methods with "
          f"{sum(map(len, table.values()))} class variants, {len(pool)} fingerprints; image {hashlib.sha256(image.data).hexdigest()[:12]}")
    payload = json.dumps({'patterns': patterns, 'methods': table, 'fingerprints': pool}, separators=(',', ':'))
    output.write_text('// Generated by tools/abi/windows/gen_windows_abi.py. No runtime addresses or build gates.\n{\n' +
                      ',\n'.join('R"WINABI(' + payload[i:i + 8000] + ')WINABI"' for i in range(0, len(payload), 8000)) + '\n}\n',
                      encoding='utf-8', newline='\n')
