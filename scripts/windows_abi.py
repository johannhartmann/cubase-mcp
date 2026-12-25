#!/usr/bin/env python3
"""Offline PE/code readers for generating Windows ABI evidence, never runtime addresses.

Requires capstone (generator only). Does not execute any code from the input image.
"""
import bisect
import re
import struct
from pathlib import Path
import capstone as cs
from capstone import x86_const as x86


class Image:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        d = self.data
        self.nt = struct.unpack_from('<I', d, 60)[0]
        if d[:2]!=b'MZ' or d[self.nt:self.nt+4]!=b'PE\0\0':
            raise ValueError('Expected a PE executable')
        if struct.unpack_from('<H',d,self.nt+4)[0]!=0x8664:
            raise ValueError('This generator supports x64 PE only; validate Arm64EC natively with its own decoder')
        self.base = struct.unpack_from('<Q', d, self.nt + 48)[0]
        count = struct.unpack_from('<H', d, self.nt + 6)[0]
        optional = struct.unpack_from('<H', d, self.nt + 20)[0]
        self.sections = []
        for i in range(count):
            at = self.nt + 24 + optional + i * 40
            size, rva, rawsize, raw = struct.unpack_from('<IIII', d, at + 8)
            flags = struct.unpack_from('<I', d, at + 36)[0]
            self.sections.append((rva, rawsize, raw, flags))
        self.code = [(r, d[o:o+n]) for r, n, o, f in self.sections if f & 0x20000000]
        self.md = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_64)
        self.md.detail = True
        pdata, size = struct.unpack_from('<II', d, self.nt + 24 + 112 + 24)
        self.ends = {a: b for a,b,_ in struct.iter_unpack('<III', self.at(pdata, size))}
        self.starts = sorted(self.ends)
        self._vts = None
        self._refs = None
        self._patterns = {}

    def at(self, rva, size):
        for r,n,o,_ in self.sections:
            if r <= rva and rva + size <= r+n:
                return self.data[o+rva-r:o+rva-r+size]
        return b''

    def offset(self, filepos):
        return next((r+filepos-o for r,n,o,_ in self.sections if o <= filepos < o+n), 0)

    def uint(self, rva, n=4):
        b = self.at(rva,n)
        return int.from_bytes(b,'little') if len(b)==n else 0

    def start(self, rva):
        i = bisect.bisect_right(self.starts,rva)-1
        return self.starts[i] if i>=0 and rva<self.ends[self.starts[i]] else rva

    def instructions(self, rva, size=160):
        return list(self.md.disasm(self.at(rva,size),rva))

    def pattern(self, start, end=None, limit=96):
        key=(start,end,limit)
        if key in self._patterns: return self._patterns[key]
        data, mask = bytearray(), bytearray()
        for ins in self.instructions(start, max(limit, 512)):
            if end is not None and ins.address >= end: break
            b, m = bytes(ins.bytes), bytearray([255]*ins.size)
            for op in ins.operands:
                if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                    m[ins.disp_offset:ins.disp_offset+ins.disp_size] = bytes(ins.disp_size)
            if (ins.group(cs.CS_GRP_JUMP) or ins.group(cs.CS_GRP_CALL)) and ins.imm_size:
                m[ins.imm_offset:ins.imm_offset+ins.imm_size] = bytes(ins.imm_size)
            # Absolute image addresses (rare, notably movabs) relocate as well.
            if ins.imm_size == 8 and self.base <= ins.operands[-1].imm < self.base + 0x10000000:
                m[ins.imm_offset:ins.imm_offset+8] = bytes(8)
            data.extend(b); mask.extend(m)
            if end is None and (len(data)>=limit or ins.group(cs.CS_GRP_RET)): break
        self._patterns[key]=(bytes(data), bytes(mask))
        return self._patterns[key]

    def matches(self, data, mask):
        runs = list(re.finditer(b'\xff+',mask))
        if not runs: return []
        anchor=max(runs,key=lambda m:m.end()-m.start())
        a,z=anchor.span(); needle=data[a:z]
        out=[]
        for base,code in self.code:
            pos=code.find(needle)
            while pos>=0:
                start=pos-a
                if start>=0 and start+len(data)<=len(code) and all((x&k)==(y&k) for x,y,k in zip(code[start:start+len(data)],data,mask)):
                    out.append(base+start)
                pos=code.find(needle,pos+1)
        return out

    def references(self, target):
        # Candidate RIP-relative addresses and direct calls; full instruction decoding
        # below rejects candidates in the middle of instructions.
        if self._refs is None:
            self._refs={}
            for base,code in self.code:
                for m in re.finditer(rb'\xe8|\xe9|[\x40-\x4f]?[\x8b\x8d\x89\x80\x81\x83\xc6\xc7][\x05\x0d\x15\x1d\x25\x2d\x35\x3d]',code):
                    at=m.start(); op=at+(1 if 0x40<=code[at]<=0x4f else 0)
                    extra=1 if code[op] in (0x80,0x83,0xc6) else 4 if code[op] in (0x81,0xc7) else 0
                    size=5 if code[at] in (232,233) else op-at+6+extra
                    if at+size>len(code): continue
                    dest=base+at+size+struct.unpack_from('<i',code,at+size-extra-4)[0]
                    self._refs.setdefault(dest,[]).append(base+at)
        for rva in self._refs.get(target,[]):
            for ins in self.instructions(self.start(rva),min(16384,rva-self.start(rva)+16)):
                if ins.address==rva: yield ins; break

    def vtables(self):
        if self._vts is not None: return self._vts
        d=self.data
        names={self.offset(m.start()-16):m.group().decode('ascii') for m in re.finditer(rb'\.\?A[VU][^\x00]{1,250}@@',d)}
        out=[]
        pointers={}
        maxr=max(r+n for r,n,_,_ in self.sections)
        for r,n,o,flags in self.sections:
            if flags & 0x20000000: continue
            for j,(ptr,) in enumerate(struct.iter_unpack('<Q',d[o:o+n//8*8])):
                if self.base <= ptr < self.base+maxr:
                    pointers.setdefault(ptr,[]).append(r+j*8+8)
        # COLs live in non-executable image data and carry their own RVA.
        for r,n,o,flags in self.sections:
            if flags & 0x20000000: continue
            for at in range(o,o+n-24,4):
                if d[at:at+4]!=b'\1\0\0\0': continue
                sig,offset,construction,typ,hierarchy,selfr=struct.unpack_from('<IIIIII',d,at)
                if construction or typ not in names or selfr!=r+at-o or offset>0x100000: continue
                count=self.uint(hierarchy+8); array=self.uint(hierarchy+12)
                if not 0<count<512: continue
                bases=[]
                for j in range(count):
                    desc=self.uint(array+j*4)
                    t=self.uint(desc); disp=self.uint(desc+8)
                    if t in names: bases.append((names[t],disp))
                for vt in pointers.get(self.base+selfr,[]):
                    if any(a<=self.uint(vt,8)-self.base<a+len(code) for a,code in self.code):
                        slots=[]
                        for j in range(512):
                            fn=self.uint(vt+j*8,8)-self.base
                            if not any(a<=fn<a+len(code) for a,code in self.code): break
                            slots.append(fn)
                        out.append({'name':names[typ],'offset':offset,'bases':bases,'rva':vt,'slots':slots})
        self._vts=out
        return out


def mangled(name):
    return '.?AV'+'@'.join(reversed(('Steinberg::'+name).split('::')))+'@@'


def decoded(name):
    parts=[]
    for part in name[4:].split('@'):
        if not part:break
        parts.append(part)
    return '::'.join(reversed(parts))
