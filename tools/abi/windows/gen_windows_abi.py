#!/usr/bin/env python3
"""Generate relocation-independent Windows code evidence from a local reference PE.

The architecture of the image selects the catalog. This file decodes x64 and needs
Capstone; gen_windows_abi_arm64ec.py decodes Arm64EC with the standard library.
The reference manifest is offline input, never a runtime lookup table. A pattern
must be unique in the reference image.
"""
import argparse
import hashlib
import json
import sys
from pathlib import Path
from windows_abi_arm64ec import is_arm64ec
try:
    from windows_abi import Image, mangled, decoded
    from capstone import x86_const as x86
except ModuleNotFoundError as error:
    if error.name != 'capstone': raise
    Image=None

ROOT = Path(__file__).resolve().parents[3]
REFERENCE = Path(__file__).with_name('windows_abi_reference.json')


def encoded(data,mask):
    # Masked operands cannot distinguish fingerprints (especially jump thunks).
    return {'bytes':bytes(b & m for b,m in zip(data,mask)).hex(),'mask':mask.hex()}


def context(image, ins, capture, width, kind, add=0, consensus=False):
    begin=image.start(ins.address)
    instrs=image.instructions(begin,ins.address-begin+160)
    index=next(i for i,v in enumerate(instrs) if v.address==ins.address)
    for before,after in [(6,8),(12,12),(24,16),(40,24)]:
        start=instrs[max(0,index-before)].address
        last=instrs[min(len(instrs)-1,index+after)]
        data,mask=image.pattern(start,last.address+last.size)
        cap=ins.address-start+capture
        mask=bytearray(mask); mask[cap:cap+width]=bytes(width)
        hits=image.matches(data,mask)
        constraints=[]
        if len(hits)>1:
            vts={v['rva']:v for v in image.vtables()}
            for ref in image.instructions(start,len(data)):
                for op in ref.operands:
                    if op.type!=x86.X86_OP_MEM or op.mem.base!=x86.X86_REG_RIP:continue
                    target=ref.address+ref.size+op.mem.disp
                    if target not in vts:continue
                    vt=vts[target];bases=[decoded(n) for n,d in vt['bases'] if d==vt['offset']]
                    constraints.append({'at':ref.address-start+ref.disp_offset,'relative':ref.address-start+ref.size,
                                        'type':decoded(vt['name']),'base':bases[0]})
                    hits=[h for h in hits if h+ref.address-start+ref.size+
                          int.from_bytes(image.at(h+ref.address-start+ref.disp_offset,4),'little',signed=True)==target]
        values={int.from_bytes(image.at(hit+cap,width),'little',signed=True) for hit in hits}
        if hits==[start] or (consensus and start in hits and len(hits)<=16 and len(values)==1):
            return {**encoded(data,mask),'capture':cap,'width':width,'kind':kind,
                    'relative':ins.address-start+ins.size,'add':add,'consensus':len(hits)>1,'refs':constraints}
    return None


def track_disabled(image):
    # The filter negates a single bool predicate on the complete track object.
    candidates = set()
    for v in image.vtables():
        if v['offset'] or decoded(v['name']) != 'Steinberg::TrackNotDisabledFilter':
            continue
        for address in v['slots']:
            ins = list(image.instructions(address, 32))
            if ([i.mnemonic for i in ins[:6]] == ['sub', 'mov', 'call', 'xor', 'add', 'ret']
                    and ins[1].op_str == 'rcx, rdx' and ins[2].imm_size == 4 and ins[3].op_str == 'al, 1'):
                candidates.add(ins[2].operands[0].imm)
    if len(candidates) != 1:
        raise ValueError('Missing or ambiguous disabled predicate')
    return {**code_pattern(image, candidates.pop()), 'result': 'code'}


def code_pattern(image, addr):
    for limit in [64,128,256]:
        data,mask=image.pattern(addr,limit=limit)
        if len(data)>=8 and image.matches(data,mask)==[addr]:
            return {**encoded(data,mask),'kind':'address','add':0}
    # Constructors/factories can differ only in the class vtable they install.
    # Keep that semantic reference instead of treating masked relocations as identity.
    vts={v['rva']:v for v in image.vtables()}
    constraints=[]; expected=[]
    for ins in image.instructions(addr,len(data)):
        if not ins.disp_size: continue
        for op in ins.operands:
            if op.type==x86.X86_OP_MEM and op.mem.base==x86.X86_REG_RIP:
                target=ins.address+ins.size+op.mem.disp
                if target not in vts: continue
                vt=vts[target]
                bases=[decoded(n) for n,d in vt['bases'] if d==vt['offset']]
                constraints.append({'at':ins.address-addr+ins.disp_offset,'relative':ins.address-addr+ins.size,
                                    'type':decoded(vt['name']),'base':bases[0]})
                expected.append(target)
    if constraints:
        found=[]
        for candidate in image.matches(data,mask):
            if all(candidate+c['relative']+int.from_bytes(image.at(candidate+c['at'],4),'little',signed=True)==t
                   for c,t in zip(constraints,expected)): found.append(candidate)
        if found==[addr]:
            return {**encoded(data,mask),'kind':'address','add':0,'refs':constraints}
    for ins in image.references(addr):
        if ins.imm_size==4: capture=ins.imm_offset
        elif ins.disp_size==4: capture=ins.disp_offset
        else: continue
        p=context(image,ins,capture,4,'relative')
        if p:
            data,mask=image.pattern(addr,limit=48)
            p['target']=encoded(data,mask)
            return p
    for vt in image.vtables():
        if addr not in vt['slots']: continue
        slot=vt['slots'].index(addr)
        own=encoded(*image.pattern(addr,limit=64))
        patterns={j:encoded(*image.pattern(vt['slots'][j],limit=64)) for j in range(max(0,slot-16),min(len(vt['slots']),slot+17))}
        if list(patterns.values()).count(own)==1:
            bases=[decoded(n) for n,d in vt['bases'] if d==vt['offset']]
            return {'kind':'vtable','type':decoded(vt['name']),'base':bases[0], 'slot':slot,'pattern':own}
    raise ValueError(f'Cannot uniquely recognize code at {addr:x}')


def data_pattern(image,addr):
    for ins in image.references(addr):
        if ins.disp_size!=4: continue
        p=context(image,ins,ins.disp_offset,4,'relative')
        if p: return p
    raise ValueError(f'Cannot uniquely recognize data reference to {addr:x}')


def methods(image, ref):
    specs={k:(k.rsplit('::',1)[0],v['slot']) for k,v in ref['methods'].items()}
    specs.update({k:(k.rsplit('::',1)[0],v) for k,v in ref['binding'].items()})
    specs.update({'MMidiPartEvent::node':('MMidiPartEvent',70),'MTrackEvent::node':('MTrackEvent',70),
                  'MDataNode::timeFormat':('MDataNode',33),'MDataNode::setTimeFormat':('MDataNode',34)})
    out={}; pool=[]; cache={}
    def fp(fn):
        data,mask=image.pattern(fn,limit=64)
        data=bytes(b & m for b,m in zip(data,mask))
        key=(data,mask)
        if key not in cache: cache[key]=len(pool); pool.append(encoded(data,mask))
        return cache[key]
    for id,(base,slot) in specs.items():
        rows=[]
        for vt in image.vtables():
            bases=[base]
            # The shared track-insertion path also asks the project root for its
            # MTrackList. MRoot has the same semantic accessor independently
            # of the MTrackEvent inheritance tree.
            if id=='MTrackEvent::node': bases.append('MRoot')
            if vt['offset'] or not any((mangled(b),0) in vt['bases'] for b in bases) or slot>=len(vt['slots']): continue
            lo,hi=max(0,slot-24), min(len(vt['slots']),slot+25)
            ids={j:fp(vt['slots'][j]) for j in range(lo,hi)}
            def matches(j, pattern):
                if not 0 <= j < len(vt['slots']): return False
                fn=image.uint(vt['rva']+j*8,8)-image.base
                data=bytes.fromhex(pattern['bytes']); mask=bytes.fromhex(pattern['mask'])
                actual=image.at(fn,len(data))
                return len(actual)==len(data) and all((a&m)==b for a,b,m in zip(actual,data,mask))
            def occurrences(j, pattern):
                return [n for n in range(max(0,j-24),j+25) if matches(n,pattern)]
            anchors=[]
            for side in [range(slot-1,lo-1,-1),range(slot+1,hi)]:
                for j in side:
                    if len(pool[ids[j]]['bytes'])>=12 and occurrences(j,pool[ids[j]])==[j]:
                        anchors.append([j-slot,ids[j]]); break
            if occurrences(slot,pool[ids[slot]])!=[slot] and len(anchors)<2:
                print(f'Unresolved variant: {id} on {decoded(vt["name"])} (ambiguous code)',flush=True)
                continue
            rows.append({'type':decoded(vt['name']),'slot':slot,'pattern':ids[slot],'anchors':anchors})
        if not rows: raise ValueError(f'No RTTI vtables for {id}')
        if id=='MTrackEvent::node' and not any(r['type']=='Steinberg::MRoot' for r in rows):
            raise ValueError('Missing project-root node accessor used when inserting tracks')
        out[id]=rows
    return out,pool


def verify_fields(image, manifest, patterns):
    """Check every discovery recipe against the reference before shipping evidence.

    Values here validate offline inputs only. They are never emitted in the catalog.
    """
    decoded={}
    def value(id):
        if id in decoded: return decoded[id]
        recipe=manifest['field_recipes'][id]
        if 'sum' in recipe: result=sum(value(part) for part in recipe['sum'])
        else:
            ins=next(iter(image.instructions(recipe['instruction'],32)))
            immediate=recipe.get('operand','disp')=='imm'
            start,width=(ins.imm_offset,ins.imm_size) if immediate else (ins.disp_offset,ins.disp_size)
            result=int.from_bytes(ins.bytes[start:start+width],'little',signed=not immediate)+recipe.get('add',0)
            if 'subtract' in recipe: result-=value(recipe['subtract'])
        decoded[id]=result
        return result
    for id,expected in manifest['fields'].items():
        actual=value(id)
        if actual!=expected: raise ValueError(f'Field discovery mismatch for {id}: {actual} != {expected}')
        if patterns[id]['result']!='field': raise ValueError(f'Wrong catalog kind for {id}')
    print(f"Verified {len(decoded)} reference layout expressions",flush=True)


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('image'); ap.add_argument('--output',help='default: source/windows_<architecture>_fingerprints.inc')
    ap.add_argument('--only',choices=['code','methods','fields','all'],default='all',help='x64 only')
    args=ap.parse_args()
    manifest=json.loads(REFERENCE.read_text())
    if is_arm64ec(Path(args.image).read_bytes()):
        from gen_windows_abi_arm64ec import generate
        return generate(args.image,manifest,Path(args.output or ROOT/'source/windows_arm64ec_fingerprints.inc'))
    if not Image: raise SystemExit('Capstone is required for an x64 image: python -m pip install capstone')
    # Some editor helpers have different native representations on each ABI.
    # Reference-only recipes belong to that architecture, never to the shared layout.
    for key in ('fields', 'field_recipes', 'call_recipes'):
        manifest[key] = {**manifest.get(key, {}), **manifest['x64'].get(key, {})}
    args.output=args.output or ROOT/'source/windows_x64_fingerprints.inc'
    image=Image(args.image)
    ref={**manifest['x64'],'binding':manifest['binding']}
    output=Path(args.output)
    cache=ROOT/'build/windows-abi-generated.json'
    cache.parent.mkdir(exist_ok=True)
    identity=hashlib.sha256(image.data+REFERENCE.read_bytes()).hexdigest()
    result=json.loads(cache.read_text()) if args.only!='all' and cache.exists() else {}
    if result and result.get('input_digest')!=identity:
        raise ValueError('Generator cache belongs to different inputs; regenerate with --only=all')
    if not result: result={'input_digest':identity,'patterns':{},'methods':{},'fingerprints':[]}
    if args.only in ('code','all'):
        for kind,name in [('code','functions'),('data','resources')]:
            for id,addr in ref[name].items():
                p=(code_pattern if kind=='code' else data_pattern)(image,addr)
                p['result']=kind
                result['patterns'][id]=p
                print(f'{kind}: {id}',flush=True)
                cache.write_text(json.dumps(result))
    if args.only in ('methods','all'):
        result['methods'],result['fingerprints']=methods(image,ref)
        cache.write_text(json.dumps(result))
        print(f"methods: {len(result['methods'])}, fingerprints: {len(result['fingerprints'])}",flush=True)
    if args.only in ('fields','all'):
        for id,recipe in manifest.get('call_recipes',{}).items():
            ins=next(iter(image.instructions(recipe['instruction'],32)))
            p=context(image,ins,ins.imm_offset,ins.imm_size,'relative')
            if not p:raise ValueError(f'No unique call witness for {id}')
            p['result']='code';p['target_id']=recipe['target'];result['patterns'][id]=p
        recipes=manifest.get('field_recipes',{})
        for id,recipe in recipes.items():
            if 'sum' in recipe:
                result['patterns'][id]={'kind':'sum','result':'field','sum':recipe['sum']}
                continue
            ins=next(iter(image.instructions(recipe['instruction'],32)))
            which=recipe.get('operand','disp')
            capture,width=(ins.disp_offset,ins.disp_size) if which=='disp' else (ins.imm_offset,ins.imm_size)
            p=context(image,ins,capture,width,'value',recipe.get('add',0),consensus=True)
            if not p: raise ValueError(f'No unique field witness for {id}')
            p['result']='field'; p['signed']=which=='disp'
            if 'subtract' in recipe: p['subtract']=recipe['subtract']
            result['patterns'][id]=p
            cache.write_text(json.dumps(result))
        missing=set(manifest['fields'])-result['patterns'].keys()
        if missing: raise ValueError('Missing field witnesses: '+', '.join(sorted(missing)))
        verify_fields(image,manifest,result['patterns'])
        cache.write_text(json.dumps(result))
    result['patterns']['MTrackEvent::isDisabled'] = track_disabled(image)
    payload=json.dumps({k:v for k,v in result.items() if k!='input_digest'},separators=(',',':'))
    output.write_text('// Generated by tools/abi/windows/gen_windows_abi.py. No runtime addresses or build gates.\n{\n'+
                      ',\n'.join('R"WINABI('+payload[i:i+8000]+')WINABI"' for i in range(0,len(payload),8000))+'\n}\n')


if __name__=='__main__': main()
