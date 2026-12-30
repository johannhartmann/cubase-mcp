#!/usr/bin/env python3
"""Offline reader for an Arm64EC PE: A64 operands, code patterns, references and MSVC RTTI. Never runtime addresses.

Needs only the standard library: A64 instructions are 4 bytes long, and only the few forms that carry a branch target,
an image address or a layout operand have to be decoded. source/arm64_operands.h decodes the same forms at run time.
"""
import array
import bisect
import re
import struct
from pathlib import Path

BRANCH = 0x14000000


def signed(value, bits):
    return value - (1 << bits) if value >> (bits - 1) & 1 else value


def branch(word):
    """b, bl: byte displacement"""
    return signed(word & 0x3FFFFFF, 26) * 4 if word & 0x7C000000 == BRANCH else None


def conditional(word):
    """b.cond, cbz, cbnz, tbz, tbnz: byte displacement"""
    if word & 0xFF000000 == 0x54000000 or word & 0x7E000000 == 0x34000000:
        return signed(word >> 5 & 0x7FFFF, 19) * 4
    if word & 0x7E000000 == 0x36000000:
        return signed(word >> 5 & 0x3FFF, 14) * 4
    return None


def adrp(word):
    """adrp: (rd, page displacement in bytes)"""
    if word & 0x9F000000 != 0x90000000:
        return None
    return word & 31, signed((word >> 5 & 0x7FFFF) << 2 | word >> 29 & 3, 21) << 12


def memory(word):
    """ldr/str of any size, scaled imm12 or unscaled imm9 (no write-back): (rn, rt, displacement, bytes, is a store)"""
    size, vector, opc = word >> 30, word >> 26 & 1, word >> 22 & 3
    if vector and opc & 2:
        if size:
            return None
        size = 4
    if not vector and (size == 3 and opc >= 2 or size == 2 and opc == 3):
        return None  # prefetch, unallocated
    store = opc in (0, 2) if vector else opc == 0
    if word & 0x3B000000 == 0x39000000:
        return word >> 5 & 31, word & 31, (word >> 10 & 0xFFF) << size, 1 << size, store
    if word & 0x3B200C00 == 0x38000000:
        return word >> 5 & 31, word & 31, signed(word >> 12 & 0x1FF, 9), 1 << size, store
    return None


def pair(word):
    """ldp/stp with a signed offset (no write-back): (rn, rt, rt2, displacement, bytes of one, is a store)"""
    if word & 0x3B800000 != 0x29000000:
        return None
    opc, vector = word >> 30, word >> 26 & 1
    if opc == 3 or (opc == 1 and not vector and not word >> 22 & 1):
        return None
    size = 4 << opc if vector else 8 if opc == 2 else 4
    return word >> 5 & 31, word & 31, word >> 10 & 31, signed(word >> 15 & 127, 7) * size, size, not word >> 22 & 1


def add(word):
    """add/sub (no flags), immediate, also shifted by 12: (rn, rd, signed value)"""
    if word & 0x3F800000 != 0x11000000:
        return None
    value = (word >> 10 & 0xFFF) << (12 if word >> 22 & 1 else 0)
    return word >> 5 & 31, word & 31, -value if word >> 30 & 1 else value


def move(word):
    """movz: (rd, value)"""
    return (word & 31, (word >> 5 & 0xFFFF) << 16 * (word >> 21 & 3)) if word & 0x7F800000 == 0x52800000 else None


def copy(word):
    """mov xd, xm: (rm, rd)"""
    return (word >> 16 & 31, word & 31) if word & 0xFFE0FFE0 == 0xAA0003E0 else None


def low(word, page):
    """the byte offset that an add, ldr or str adds to the page register, if it uses that register"""
    a = add(word)
    if a and word >> 31 and a[0] == page and a[2] >= 0 and not word >> 22 & 1:
        return a[2]
    m = memory(word)
    return m[2] if m and m[0] == page and word & 0x3B000000 == 0x39000000 else None


def written(word):
    """the general register an instruction writes, for following a page or 'this'; None if it writes none"""
    m, p = memory(word), pair(word)
    if m:
        return None if m[4] or word >> 26 & 1 else m[1]
    if p:
        return None if p[5] or word >> 26 & 1 else p[1]
    if branch(word) is not None or conditional(word) is not None or word & 0xFE000000 == 0xD6000000:
        return None
    if word & 0x3B000000 in (0x28000000, 0x29000000, 0x38000000) and not word >> 22 & 1:
        return None  # other stores
    if word & 0x0E000000 == 0x0E000000 and word & 0x7F20FC00 != 0x1E200000:
        return None  # vector arithmetic
    return word & 31


def operand_mask(word, pages):
    """the bits that change when code or data moves: branch targets, pages and the offsets added to them"""
    if branch(word) is not None:
        return 0xFC000000
    if word & 0x7E000000 == 0x36000000:
        return 0xFFF8001F
    if conditional(word) is not None or word & 0x3B000000 == 0x18000000:
        return 0xFF00001F
    if word & 0x1F000000 == 0x10000000:
        return 0x9F00001F
    if word >> 5 & 31 in pages and low(word, word >> 5 & 31) is not None:
        return 0xFFC003FF
    return 0xFFFFFFFF


def is_arm64ec(data):
    """An Arm64EC executable says AMD64 in its header; the hybrid metadata of the load configuration tells it apart."""
    nt = struct.unpack_from('<I', data, 60)[0]
    if data[:2] != b'MZ' or data[nt:nt + 4] != b'PE\0\0' or struct.unpack_from('<H', data, nt + 4)[0] != 0x8664:
        return False
    return Image(data=data, probe=True).hybrid != 0


def mangled(name):
    return '.?AV' + '@'.join(reversed(('Steinberg::' + name).split('::'))) + '@@'


def decoded(name):
    return '::'.join(reversed(name[4:].split('@@')[0].split('@')))


class Image:
    def __init__(self, path=None, data=None, probe=False):
        self.data = d = data if data is not None else Path(path).read_bytes()
        nt = struct.unpack_from('<I', d, 60)[0]
        if d[:2] != b'MZ' or d[nt:nt + 4] != b'PE\0\0':
            raise ValueError('Expected a PE executable')
        self.base = struct.unpack_from('<Q', d, nt + 48)[0]
        count, optional = struct.unpack_from('<H', d, nt + 6)[0], struct.unpack_from('<H', d, nt + 20)[0]
        self.sections = []
        for i in range(count):
            at = nt + 24 + optional + i * 40
            size, rva, rawsize, raw = struct.unpack_from('<IIII', d, at + 8)
            self.sections.append((rva, min(size, rawsize), raw, struct.unpack_from('<I', d, at + 36)[0]))
        config, size = struct.unpack_from('<II', d, nt + 24 + 112 + 80)
        self.hybrid = self.uint(config + 0xC8, 8) if config and self.uint(config) >= 0xD0 else 0
        if probe:
            return
        if not self.hybrid:
            raise ValueError('Expected an Arm64EC executable')
        meta = struct.unpack('<20I', self.at(self.hybrid - self.base, 80))
        # Only these ranges hold A64 code for an Arm64EC process; the rest of the sections is x64 code and thunks.
        self.arm = [(s & ~3, s - (s & 3) + n) for s, n in struct.iter_unpack('<II', self.at(meta[1], meta[2] * 8)) if s & 3 == 1]
        self.code = [(r, d[o:o + n]) for r, n, o, f in self.sections if f & 0x20000000]
        self.ends = {}
        for begin, unwind in struct.iter_unpack('<II', self.at(meta[16], meta[17] // 8 * 8)):
            if any(a <= begin < z for a, z in self.arm):
                self.ends[begin] = begin + 4 * (unwind >> 2 & 0x7FF if unwind & 3 else self.uint(unwind) & 0x3FFFF)
        self.starts = sorted(self.ends)
        self._vts = self._calls = self._pages = None
        self._masks = {}

    def at(self, rva, size):
        for r, n, o, _ in self.sections:
            if r <= rva and rva + size <= r + n:
                return self.data[o + rva - r:o + rva - r + size]
        return b''

    def uint(self, rva, n=4):
        b = self.at(rva, n)
        return int.from_bytes(b, 'little') if len(b) == n else 0

    def word(self, rva):
        return self.uint(rva)

    def is_arm(self, rva):
        return not rva & 3 and any(a <= rva < z for a, z in self.arm)

    def function(self, rva):
        """(start, end) from the unwind data. Code before the first prologue (an early test of an argument) has none: it
        starts at rva and runs into the function behind it. So does a leaf function, which ends before the next one."""
        i = bisect.bisect_right(self.starts, rva) - 1
        if i >= 0 and rva < self.ends[self.starts[i]]:
            return self.starts[i], self.ends[self.starts[i]]
        if i + 1 == len(self.starts):
            return rva, rva + 256
        end = self.starts[i + 1]
        last = self.word(end - 4)
        if end - rva <= 64 and last and not self.leaves(last):
            end = self.ends[end]
        return rva, end

    @staticmethod
    def leaves(word):
        return word & 0xFFFFFC1F in (0xD65F0000, 0xD61F0000) or word & 0xFC000000 == BRANCH

    def masks(self, start, end):
        """words and masks of a stretch of code, following page registers in address order"""
        key = (start, end)
        if key not in self._masks:
            words = struct.unpack(f'<{(end - start) // 4}I', self.at(start, (end - start) // 4 * 4))
            pages, out = set(), []
            for w in words:
                out.append((w, operand_mask(w, pages)))
                if w & 0xFC000000 == 0x94000000 or w & 0xFFFFFC1F == 0xD63F0000:
                    pages -= set(range(18))  # a call keeps only x19 and later
                    continue
                reg = written(w)
                pages.discard(reg)
                if adrp(w):
                    pages.add(reg)
            self._masks[key] = out
        return self._masks[key]

    def slice(self, start, end, first, last):
        part = self.masks(start, end)[(first - start) // 4:(last - start) // 4]
        return struct.pack(f'<{len(part)}I', *(w for w, _ in part)), struct.pack(f'<{len(part)}I', *(m for _, m in part))

    def pattern(self, start, limit=96):
        """the first instructions of a function, at most to the end that no earlier branch jumps over"""
        _, end = self.function(start)
        furthest, stop = start, start
        while stop < min(end, start + limit):
            w = self.word(stop)
            jump = conditional(w)
            if jump is not None:
                furthest = max(furthest, stop + jump)
            stop += 4
            if self.leaves(w) and furthest < stop:
                break
        return self.slice(start, max(end, stop), start, stop)

    def matches(self, data, mask):
        runs = list(re.finditer(b'\xff+', mask))
        if not runs:
            return []
        a, z = max(runs, key=lambda m: m.end() - m.start()).span()
        needle, out = data[a:z], []
        want, bits = int.from_bytes(data, 'little'), int.from_bytes(mask, 'little')
        want &= bits
        for base, code in self.code:
            pos = code.find(needle)
            while pos >= 0:
                start = pos - a
                if start >= 0 and not (base + start) & 3 and start + len(data) <= len(code) and \
                        int.from_bytes(code[start:start + len(data)], 'little') & bits == want:
                    out.append(base + start)
                pos = code.find(needle, pos + 1)
        return out

    def words(self):
        for a, z in self.arm:
            for base, code in self.code:
                if base <= a < base + len(code):
                    yield a, array.array('I', code[a - base:(min(z, base + len(code)) - base) // 4 * 4])

    def calls(self, target):
        """b and bl to target"""
        if self._calls is None:
            self._calls = {}
            for base, words in self.words():
                for i, w in enumerate(words):
                    if w & 0x7C000000 == BRANCH:
                        self._calls.setdefault(base + 4 * i + signed(w & 0x3FFFFFF, 26) * 4, []).append(base + 4 * i)
        return self._calls.get(target, [])

    def page_uses(self, target):
        """(adrp, low) instruction pairs that form the address target"""
        if self._pages is None:
            self._pages = {}
            for base, words in self.words():
                for i, w in enumerate(words):
                    if w & 0x9F000000 == 0x90000000:
                        at = base + 4 * i
                        self._pages.setdefault((at & ~0xFFF) + adrp(w)[1], []).append(at)
        for at in self._pages.get(target & ~0xFFF, []):
            use = self.page_use(at)
            if use and use[1] == target:
                yield at, use[0]

    def page_use(self, at, span=24):
        """the first instruction that uses the page of the adrp at 'at' and the address both form: (low, address)"""
        reg, page = adrp(self.word(at))
        _, end = self.function(at)
        for rva in range(at + 4, min(end, at + 4 * span), 4):
            w = self.word(rva)
            offset = low(w, reg)
            if offset is not None:
                return rva, (at & ~0xFFF) + page + offset
            if written(w) == reg or branch(w) is not None:
                return None
        return None

    def vtables(self):
        if self._vts is not None:
            return self._vts
        d = self.data
        names = {}
        for r, n, o, flags in self.sections:
            if not flags & 0x20000000:
                for m in re.finditer(rb'\.\?A[VU][^\x00]{1,250}@@', d[o:o + n]):
                    names[r + m.start() - 16] = m.group().decode('ascii')
        first, last = self.code[0][0], max(r + len(c) for r, c in self.code)
        locators, out = {}, []
        for r, n, o, flags in self.sections:
            if flags & 0x20000000:
                continue
            section = d[o:o + n]
            at = section.find(b'\1\0\0\0')
            while at >= 0:
                if not at & 3 and at + 24 <= n:
                    _, offset, construction, typ, hierarchy, own = struct.unpack_from('<IIIIII', section, at)
                    if own == r + at and typ in names and not construction and offset <= 0x100000:
                        count, table = self.uint(hierarchy + 8), self.uint(hierarchy + 12)
                        if 0 < count < 512:
                            bases = []
                            for j in range(count):
                                desc = self.uint(table + j * 4)
                                if self.uint(desc) in names:
                                    bases.append((names[self.uint(desc)], self.uint(desc + 8)))
                            locators[self.base + own] = (names[typ], offset, bases)
                at = section.find(b'\1\0\0\0', at + 1)
        for r, n, o, flags in self.sections:
            if flags & 0x20000000:
                continue
            pointers = array.array('Q', d[o:o + n // 8 * 8])
            for i, value in enumerate(pointers):
                if value not in locators:
                    continue
                slots = []
                for fn in pointers[i + 1:i + 1025]:
                    if not first <= fn - self.base < last:
                        break
                    slots.append(fn - self.base)
                if slots:
                    name, offset, bases = locators[value]
                    out.append({'name': name, 'offset': offset, 'bases': bases, 'rva': r + 8 * i + 8, 'slots': slots})
        self._vts = out
        return out
