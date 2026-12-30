import sys, struct, subprocess, re
f, targets = sys.argv[1], [int(x,16) for x in sys.argv[2:]]
out = subprocess.run(["r2","-q","-c","iS~__TEXT.__text",f],capture_output=True,text=True).stdout.split()
off, size, va = int(out[1],16), int(out[2],16), int(out[3],16)
d = open(f,'rb').read()[off:off+size]
words = struct.unpack("<%dI" % (len(d)//4), d)
tset = set(targets)
for i,w in enumerate(words):
    if (w & 0x9f000000) == 0x90000000:
        rd = w & 31
        immlo = (w>>29)&3; immhi = (w>>5)&0x7ffff
        imm = ((immhi<<2)|immlo); imm = imm - (1<<21) if imm & (1<<20) else imm
        pc = va + i*4
        page = (pc & ~0xfff) + (imm<<12)
        for j in range(1,6):
            if i+j >= len(words): break
            w2 = words[i+j]
            if (w2 & 0xffc00000) == 0x91000000 and ((w2>>5)&31) == rd:   # add imm
                t = page + ((w2>>10)&0xfff)
                if t in tset: print(hex(pc), "->", hex(t))
                break
            if (w2 & 0xffc00000) in (0xf9400000, 0x3dc00000, 0xf9000000) and ((w2>>5)&31) == rd:  # ldr/str x, ldr q
                scale = 8 if (w2 & 0xffc00000) != 0x3dc00000 else 16
                t = page + ((w2>>10)&0xfff)*scale
                if t in tset: print(hex(pc), "->", hex(t), "(ldst)")
                break
