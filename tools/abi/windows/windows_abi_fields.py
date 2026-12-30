#!/usr/bin/env python3
"""List candidate layout witnesses for human review; does not silently select offsets."""
import json
import sys
from pathlib import Path
from windows_abi import Image,mangled,decoded
from capstone import x86_const as x86
import capstone as cs

def candidates(image,functions,field,value):
    base=field.rsplit('::',1)[0]
    funcs=set(v for k,v in functions.items() if k.startswith(base+'::'))
    for vt in image.vtables():
        if vt['offset']==0 and (mangled(base),0) in vt['bases']:
            funcs.update(vt['slots'])
    out=[]
    for fn in sorted(funcs):
        aliases={'rcx':0}
        size=min(4096,image.ends.get(fn,fn+128)-fn)
        for ins in image.instructions(fn,size):
            ops=ins.operands
            for op in ops:
                if op.type==x86.X86_OP_MEM and op.mem.base and not op.mem.index:
                    register=ins.reg_name(op.mem.base)
                    if register in aliases and op.mem.disp+aliases[register]==value and ins.disp_size:
                        out.append({'instruction':ins.address,'function':fn,'asm':ins.mnemonic+' '+ins.op_str,
                                    'add':aliases[register],'length':size})
            if ops and ops[0].type==x86.X86_OP_REG:
                dst=ins.reg_name(ops[0].reg)
                if len(ops)>1 and ins.mnemonic=='mov' and ops[1].type==x86.X86_OP_REG:
                    src=ins.reg_name(ops[1].reg)
                    if src in aliases: aliases[dst]=aliases[src]
                    else: aliases.pop(dst,None)
                elif len(ops)>1 and ins.mnemonic=='lea' and ops[1].type==x86.X86_OP_MEM and not ops[1].mem.index:
                    src=ins.reg_name(ops[1].mem.base)
                    if src in aliases: aliases[dst]=aliases[src]+ops[1].mem.disp
                    else: aliases.pop(dst,None)
                elif ins.mnemonic in ('add','sub') and len(ops)>1 and ops[1].type==x86.X86_OP_IMM and dst in aliases:
                    aliases[dst]+=ops[1].imm*(1 if ins.mnemonic=='add' else -1)
                elif ops[0].access & cs.CS_AC_WRITE: aliases.pop(dst,None)
            if ins.group(cs.CS_GRP_CALL):
                for reg in ('rax','rcx','rdx','r8','r9','r10','r11'): aliases.pop(reg,None)
    return sorted(out,key=lambda v:v['length'])


if __name__=='__main__':
    image=Image(sys.argv[1])
    root = Path(__file__).resolve().parents[3]
    ref=json.loads(Path(__file__).with_name('windows_abi_reference.json').read_text(encoding='utf-8'))
    out={}
    for id,value in ref['fields'].items():
        if id.endswith('Size') or id.endswith('::size'): continue
        out[id]=candidates(image,ref['x64']['functions'],id,value)
        print(id,len(out[id]),out[id][:2],flush=True)
    (root / 'build').mkdir(exist_ok=True)
    (root / 'build/windows-field-candidates.json').write_text(json.dumps(out,indent=2))
