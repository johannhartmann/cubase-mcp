# Find queryInterface call sites: x1 = adrp/add constant, x8 = [reg] (vtable slot 0), blr x8. Print IIDs.
import sys, struct, subprocess, collections
f = sys.argv[1]
secs = subprocess.run(["r2","-q","-c","iS",f],capture_output=True,text=True).stdout.splitlines()
segs=[]
for l in secs:
    p=l.split()
    if len(p)>=6 and p[0].isdigit():
        try: segs.append((int(p[1],16),int(p[2],16),int(p[3],16),int(p[4],16),p[-1]))
        except: pass
data=open(f,'rb').read()
def rd(va,n):
    for off,sz,v,vs,name in segs:
        if v<=va<v+sz: return data[off+va-v:off+va-v+n]
    return None
text=[s for s in segs if s[4].endswith("__text")][0]
off,sz,va=text[0],text[1],text[2]
w=struct.unpack("<%dI"%(sz//4),data[off:off+sz])
cnt=collections.Counter(); sites=collections.defaultdict(list)
for i in range(len(w)):
    if w[i]!=0xd63f0100: continue  # blr x8
    x1=None; slot0=False; page={}
    for j in range(i-12,i):
        ins=w[j]
        if (ins&0x9f000000)==0x90000000:
            rd_=ins&31; imm=(((ins>>5)&0x7ffff)<<2)|((ins>>29)&3)
            if imm&(1<<20): imm-=1<<21
            page[rd_]=((va+j*4)&~0xfff)+(imm<<12)
        elif (ins&0xffc00000)==0x91000000:
            rd_=ins&31; rn=(ins>>5)&31
            if rn in page: page[rd_]=page[rn]+((ins>>10)&0xfff)
            if rd_==1 and rn in page: x1=page[rd_]
        elif ins&0xfffffc1f==0xf9400008:  # ldr x8,[xN] imm 0
            slot0=True
        elif (ins&0xffc0001f)==0xf9400008: slot0=False
    if x1 and slot0:
        b=rd(x1,16)
        if b and len(b)==16:
            h=b.hex().upper(); cnt[h]+=1; sites[h].append(hex(va+i*4))
for h,c in cnt.most_common():
    print(h, c, " ".join(sites[h][:3]))
