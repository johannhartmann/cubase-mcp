# Find classes deriving from a given interface via RTTI in a Mach-O (chained-fixup tolerant).
import sys, struct, subprocess, re
f=sys.argv[1]; names=sys.argv[2:]
data=open(f,'rb').read()
segs=[]
for l in subprocess.run(["r2","-q","-c","iS",f],capture_output=True,text=True).stdout.splitlines():
    p=l.split()
    if len(p)>=6 and p[0].isdigit():
        try: segs.append((int(p[1],16),int(p[2],16),int(p[3],16),p[-1]))
        except: pass
def off2va(o):
    for so,sz,va,n in segs:
        if so<=o<so+sz: return va+o-so
def va2off(v):
    for so,sz,va,n in segs:
        if va<=v<va+sz: return so+v-va
def tgt(w):
    t=w & 0xFFFFFFFFF
    return t if t>=0x100000000 else t+0x100000000
# index all 8-byte words in data sections: target -> list of va
idx={}
for so,sz,va,n in segs:
    if "__DATA" not in n and "__const" not in n: continue
    if "__TEXT.__const" in n or "cstring" in n: continue
    for i in range(0,sz-7,8):
        w=struct.unpack_from("<Q",data,so+i)[0]
        if w==0: continue
        idx.setdefault(tgt(w),[]).append(va+i)
def cstr(va):
    o=va2off(va);
    if o is None: return None
    e=data.index(b"\0",o); return data[o:e].decode("latin1")
for name in names:
    s=data.find(b"\0"+name.encode()+b"\0")
    sva=off2va(s+1)
    tis=[p-8 for p in idx.get(sva,[])]      # typeinfo objects whose name ptr = string
    print("==",name,"string",hex(sva),"typeinfos",[hex(t) for t in tis])
    for ti in tis:
        for ref in idx.get(ti,[]):           # derived typeinfos referencing it as base
            # si: base at +16 ; vmi: bases from +24 in 16-byte steps
            for start in (ref-16, ref-24, ref-40, ref-56, ref-72, ref-88, ref-104, ref-120, ref-136):
                o=va2off(start+8)
                if o is None: continue
                nv=tgt(struct.unpack_from("<Q",data,o)[0])
                n=cstr(nv)
                if n and re.match(r"^N?\d*[A-Za-z_]",n) and len(n)<200 and n.startswith("N"):
                    print("   derived:",n,"ti",hex(start)); break
