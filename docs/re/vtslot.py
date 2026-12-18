import struct,subprocess,sys
f="cubase_arm64"; data=open(f,'rb').read()
segs=[]
for l in subprocess.run(["r2","-q","-c","iS",f],capture_output=True,text=True).stdout.splitlines():
    p=l.split()
    if len(p)>=6 and p[0].isdigit():
        try: segs.append((int(p[1],16),int(p[2],16),int(p[3],16),p[-1]))
        except: pass
def va2off(v):
    for so,sz,va,n in segs:
        if va<=v<va+sz: return so+v-va
def q(v):
    w=struct.unpack_from("<Q",data,va2off(v))[0]; t=w&0xFFFFFFFFF; return t if t>=0x100000000 else t+0x100000000
def raw(v): return struct.unpack_from("<q",data,va2off(v))[0]
def cs(v):
    o=va2off(v)
    if o is None: return None
    e=data.find(b"\0",o); s=data[o:e]
    return s.decode("latin1") if 2<len(s)<300 and all(32<=c<127 for c in s) else None
for a in sys.argv[1:]:
    a=int(a,16)
    for back in range(8,8*600,8):
        p=a-back
        ti=q(p);
        if va2off(ti+8) is None: continue
        n=cs(q(ti+8))
        if n and n.startswith("N") and -100000<raw(p-8)<=0:
            vt=p+8; print(hex(a),"class",n,"offset_to_top",raw(p-8),"vtable",hex(vt),"slot",(a-vt)//8); break
