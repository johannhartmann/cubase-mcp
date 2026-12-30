#!/usr/bin/env python3
"""Offline analysis of a Cubase executable (thin arm64 slice): RTTI, vtables, normalized code fingerprints.

Used by gen_abi_fingerprints.py; also importable for RE work:

    from abi_scan import Image
    img = Image("cubase_arm64")
    vt = img.vtable("N9Steinberg14VSTVolumeValueE")   # primary vtable (address of slot 0)
    img.fingerprint(img.slot(vt, 50))

Internal pointers in __DATA_CONST hold the target's static address; binds to external symbols (e.g. the
__cxxabiv1 type_info vtables) hold small values instead.
"""
import re
import struct
import subprocess
from functools import lru_cache

BASE = 0x100000000


def sections(path):
    out = subprocess.run(["otool", "-l", path], capture_output=True, text=True).stdout
    secs, cur = {}, {}
    for line in out.splitlines():
        line = line.strip()
        for key in ("sectname", "segname", "addr", "size", "offset"):
            if line.startswith(key + " "):
                cur[key] = line.split()[1]
        if line.startswith("offset ") and "sectname" in cur:
            secs[(cur["segname"], cur["sectname"])] = (int(cur["addr"], 16), int(cur["size"], 16), int(cur["offset"]))
            cur = {}
    return secs


class Image:
    def __init__(self, path):
        self.path = path
        self.d = open(path, "rb").read()
        self.secs = sections(path)
        self.text = self.secs[("__TEXT", "__text")]
        self.dconst = self.secs[("__DATA_CONST", "__const")]
        self._typeinfo_by_name = None
        self._vtables = None

    # --- raw access ------------------------------------------------------------------------
    def off(self, va):
        return va - BASE  # file offsets equal VM offsets in this binary (checked for __TEXT and __DATA_CONST)

    def q(self, va):
        return struct.unpack_from("<Q", self.d, self.off(va))[0]

    def ptr(self, va):
        """Decoded pointer at va (rebase target), or None for binds/garbage."""
        v = self.q(va)
        return v if BASE <= v < BASE + 0x10000000 else None

    def cstr(self, va):
        o = self.off(va)
        return self.d[o:self.d.index(b"\0", o)].decode("latin1")

    def words(self, va, n):
        return struct.unpack_from("<%dI" % n, self.d, self.off(va))

    # --- RTTI ------------------------------------------------------------------------------
    def _scan_typeinfos(self):
        """typeinfo address by mangled class name: objects in __const whose second word points to a name."""
        addr, size, fo = self.dconst
        names = {}
        tis = {}
        raw = self.d[fo:fo + size]
        cs = self.secs[("__TEXT", "__const")]
        lo, hi = cs[0], cs[0] + cs[1]
        for i in range(0, size - 16, 8):
            t = struct.unpack_from("<Q", raw, i + 8)[0]
            if not (lo <= t < hi):
                continue
            # first word of a typeinfo is a bind to the __cxxabiv1 type_info vtable (not an internal pointer)
            w0 = struct.unpack_from("<Q", raw, i)[0]
            if BASE <= w0 < BASE + 0x10000000:
                continue
            n = names.get(t)
            if n is None:
                try:
                    n = self.cstr(t)
                except Exception:
                    continue
                names[t] = n
            if re.fullmatch(r"N?\d*[A-Za-z_][\w$]*E?|N.*E", n) and len(n) > 3:
                tis.setdefault(n, addr + i)
        self._typeinfo_by_name = tis

    def typeinfo(self, name):
        if self._typeinfo_by_name is None:
            self._scan_typeinfos()
        return self._typeinfo_by_name.get(name)

    def names(self):
        if self._typeinfo_by_name is None:
            self._scan_typeinfos()
        return self._typeinfo_by_name

    @lru_cache(maxsize=None)
    def bases(self, ti):
        """[(base typeinfo, offset)] of a typeinfo: none (class), one (si) or several (vmi)."""
        nxt = self.ptr(ti + 16)
        if nxt and nxt in self._ti_set():
            return [(nxt, 0)]
        flags, count = struct.unpack_from("<II", self.d, self.off(ti + 16))
        if 0 < count < 64 and flags < 16:
            out = []
            for k in range(count):
                b = self.ptr(ti + 24 + 16 * k)
                o = struct.unpack_from("<q", self.d, self.off(ti + 32 + 16 * k))[0]
                if b:
                    out.append((b, o >> 8))
            return out
        return []

    @lru_cache(maxsize=1)
    def _ti_set(self):
        return set(self.names().values())

    @lru_cache(maxsize=1)
    def name_of_ti(self):
        return {v: k for k, v in self.names().items()}

    def offsets_of(self, ti, base_ti, at=0, seen=None):
        """Offsets of every (non-virtual) base_ti subobject in class ti."""
        if ti == base_ti:
            return {at}
        out = set()
        for b, o in self.bases(ti):
            out |= self.offsets_of(b, base_ti, at + o)
        return out

    def derives(self, ti, base_ti):
        seen, todo = set(), [ti]
        while todo:
            t = todo.pop()
            if t == base_ti:
                return True
            if t in seen:
                continue
            seen.add(t)
            todo.extend(b for b, _ in self.bases(t))
        return False

    # --- vtables ---------------------------------------------------------------------------
    def _scan_vtables(self):
        """{typeinfo: {offset_to_top: address of slot 0}}"""
        addr, size, fo = self.dconst
        raw = self.d[fo:fo + size]
        tis = self._ti_set()
        vt = {}
        for i in range(8, size - 8, 8):
            t = struct.unpack_from("<Q", raw, i)[0]
            if t not in tis:
                continue
            ott = struct.unpack_from("<q", raw, i - 8)[0]
            if -0x100000 < ott <= 0:
                vt.setdefault(t, {}).setdefault(ott, addr + i + 8)
        self._vtables = vt

    def vtable(self, name_or_ti, offset_to_top=0):
        if self._vtables is None:
            self._scan_vtables()
        ti = self.typeinfo(name_or_ti) if isinstance(name_or_ti, str) else name_or_ti
        return self._vtables.get(ti, {}).get(offset_to_top)

    def vtables(self):
        if self._vtables is None:
            self._scan_vtables()
        return self._vtables

    def slot(self, vt, k):
        return self.ptr(vt + 8 * k)

    def slot_count(self, vt, limit=400):
        n = 0
        tlo, thi = self.text[0], self.text[0] + self.text[1]
        while n < limit:
            p = self.ptr(vt + 8 * n)
            if not p or not (tlo <= p < thi):
                break
            n += 1
        return n

    # --- fingerprints ----------------------------------------------------------------------
    def fingerprint(self, fn, maxlen=48):
        """Normalized instruction words of a function (up to the first ret or maxlen): PC-relative and call
        immediates masked, so the same code at another address (or calling moved code) matches.
        Adjustor thunks are followed to the function they call. Returns (values, masks) tuples."""
        t = thunk_target(self.words(fn, 5), fn)
        return fingerprint_words(self.words(t if t else fn, maxlen))


def thunk_target(ws, fn):
    """Target of an adjustor thunk (this-pointer adjustment, then a tail branch), else None.
    Non-virtual: sub/add x0, x0, #n; b f.  Virtual: ldr x16, [x0]; ldur x16, [x16, #-n]; add x0, x0, x16; b f."""
    for k, w in enumerate(ws[:5]):
        if (w & 0xfc000000) == 0x14000000:  # b (not bl)
            if k == 0:
                return None
            imm = w & 0x3ffffff
            imm -= (1 << 26) if imm & (1 << 25) else 0
            return fn + 4 * k + 4 * imm
        adjust = ((w & 0x7f8003ff) == 0x51000000 or (w & 0x7f8003ff) == 0x11000000) and (w >> 31)  # sub/add x0, x0, #
        load = (w & 0xffc003ff) == 0xf9400010 or (w & 0xffe00c1f) == 0xf8400210 or w == 0x8b100000
        if not (adjust or load):
            return None
    return None


def fingerprint_words(ws):
    vals, masks = [], []
    page_regs = set()
    for w in ws:
        m = 0xffffffff
        if (w & 0x9f000000) == 0x90000000:  # adrp
            m = 0x9f00001f
            page_regs.add(w & 0x1f)
        elif (w & 0x9f000000) == 0x10000000:  # adr
            m = 0x9f00001f
        elif (w & 0x7c000000) == 0x14000000:  # b / bl
            m = 0xfc000000
        elif (w & 0xff000010) == 0x54000000:  # b.cond
            m = 0xff00001f
        elif (w & 0x7e000000) == 0x34000000:  # cbz/cbnz
            m = 0xff00001f
        elif (w & 0x7e000000) == 0x36000000:  # tbz/tbnz
            m = 0xfff8001f
        elif (w & 0x3b000000) == 0x18000000:  # ldr literal
            m = 0xff00001f
        elif (w & 0x7f800000) == 0x11000000 and ((w >> 5) & 0x1f) in page_regs:  # add xd, xpage, #lo12
            m = 0xffc003ff
        elif (w & 0x3b000000) == 0x39000000 and ((w >> 5) & 0x1f) in page_regs:  # ldr/str [xpage, #lo12]
            m = 0xffc003ff
        vals.append(w & m)
        masks.append(m)
        if w == 0xd65f03c0:  # ret
            break
    return tuple(vals), tuple(masks)
