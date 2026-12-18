import sys, struct, subprocess
f, lo, hi = sys.argv[1], int(sys.argv[2],16), int(sys.argv[3],16)
sec = subprocess.run(["r2","-q","-c","iS",f],capture_output=True,text=True).stdout
secs=[]
for line in sec.splitlines():
    p=line.split()
    if len(p)>=6 and p[1].startswith("0x"):
        try: secs.append((int(p[3],16), int(p[4],16), int(p[1],16), p[-1]))
        except: pass
raw=open(f,'rb').read()
def rd(va,n=80):
    for v,sz,off,name in secs:
        if v<=va<v+sz and off:
            s=raw[off+va-v:off+va-v+n]; return name, s.split(b'\0')[0]
    return None,None
text=[s for s in secs if s[3].endswith("__text")][0]
v0,sz,off,_=text
words=struct.unpack("<%dI"%((hi-lo)//4), raw[off+lo-v0:off+hi-v0])
for i,w in enumerate(words):
    if (w&0x9f000000)==0x90000000:
        rd_=w&31; imm=(((w>>5)&0x7ffff)<<2)|((w>>29)&3)
        if imm&(1<<20): imm-=1<<21
        pc=lo+i*4; page=(pc&~0xfff)+(imm<<12)
        for j in range(1,5):
            if i+j>=len(words): break
            w2=words[i+j]
            if (w2&0xffc00000)==0x91000000 and ((w2>>5)&31)==rd_:
                t=page+((w2>>10)&0xfff); name,s=rd(t)
                if name and ("cstring" in name or "const" in name) and s and all(32<=c<127 for c in s) and len(s)>2:
                    print(hex(pc), name, s[:70].decode())
                break
