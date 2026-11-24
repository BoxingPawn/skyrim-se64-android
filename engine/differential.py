#!/usr/bin/env python3
"""Generate private original-x86-64 oracle cases and compare portable C results.

Unicorn executes ONLY explicitly selected, bounded functions with no OS imports.
Oracle memory/step failures are retained as exclusions, never counted as passes.
The generated executable runs separately on HOST or ARM64 using the same cases.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct

import unicorn
from unicorn import x86_const as ux
from pe64 import Image
from lift import Function, REGS
from capstone import x86

OBJECT=0x200000000
STACK=0x300000000
STOP=0x7000000000
PAGE=4096
ARITH=2261
REG_NAMES=['RAX','RCX','RDX','RBX','RSP','RBP','RSI','RDI']+[f'R{i}'for i in range(8,16)]
UC_REGS=[getattr(ux,'UC_X86_REG_'+name)for name in REG_NAMES]
INPUT_HEAD=struct.Struct('<18Q') # function index, flags, 16 GPRs
OUTPUT_HEAD=struct.Struct('<20Q') # error, rip, flags, defined mask, GPRs
XMM_SIZE=256
INPUT_SIZE=INPUT_HEAD.size+XMM_SIZE+2*PAGE
OUTPUT_SIZE=OUTPUT_HEAD.size+XMM_SIZE+2*PAGE


def prepare(exe, manifest, directory, count):
    image=Image(exe)
    metadata=json.loads(manifest.read_text())
    if metadata['input_sha256']!=image.sha256:
        raise ValueError('manifest input digest mismatch')
    directory.mkdir(parents=True,exist_ok=True)
    (directory/'image.bin').write_bytes(image.data)
    uc=unicorn.Uc(unicorn.UC_ARCH_X86,unicorn.UC_MODE_64)
    uc.mem_map(image.base,(len(image.data)+PAGE-1)//PAGE*PAGE,unicorn.UC_PROT_READ|unicorn.UC_PROT_EXEC)
    uc.mem_write(image.base,image.data)
    for address in (OBJECT,STACK):
        uc.mem_map(address,PAGE)
    rng=random.Random(0x53453634)
    visited=set()
    uc.hook_add(unicorn.UC_HOOK_CODE,lambda _uc,address,_size,_data:visited.add(address))
    edges=[0,1,2,7,31,32,63,64,127,128,255,256,0x7fffffff,0x80000000,
           0xffffffff,0x100000000,0x7fffffffffffffff,0x8000000000000000,0xffffffffffffffff]
    summaries=[]; total=0
    with (directory/'input.bin').open('wb')as inputs,(directory/'expected.bin').open('wb')as expected:
        decoded={int(a,16):Function(image,int(a,16),allow_calls=metadata.get('direct_call_closures',False))
                 for a in metadata.get('translated_addresses',[e['address']for e in metadata['functions']])}
        for index,entry in enumerate(metadata['functions']):
            address=int(entry['address'],16); fn=Function(image,address,allow_calls=metadata.get('direct_call_closures',False))
            pointers=set()
            closure={address};pending=list(fn.calls)
            while pending:
                target=pending.pop()
                if target not in closure:
                    closure.add(target);pending.extend(decoded[target].calls)
            for ins in (i for a in closure for i in decoded[a].instructions.values()):
                for operand in ins.operands:
                    if operand.type==x86.X86_OP_MEM and operand.mem.base:
                        name=ins.reg_name(operand.mem.base)
                        if name in REGS:
                            pointers.add(REGS[name][0])
            successful=0; exclusions={}
            executed=set()
            for case in range(count):
                scalar=edges[case] if case<len(edges)else None
                regs=[scalar if scalar is not None else rng.getrandbits(64)for _ in range(16)]
                # Each directly addressed input points above 4 GiB. Scalar/index
                # roles remain unconstrained; invalid combinations are exclusions.
                for reg in pointers-{4}:
                    regs[reg]=OBJECT+0x800+reg*32
                regs[4]=STACK+0x808 # Win64 callee entry: RSP%16 == 8.
                flags=2|(rng.getrandbits(12)&ARITH)
                if case%8==0:
                    objects=bytes(PAGE)
                elif case%8==1:
                    objects=bytes([255])*PAGE
                elif case%8 in (2,3):
                    # Pointer-rich fixtures exercise real linked structures as
                    # well as simple scalar accessors. This is not a valid game
                    # object model; successful machine-code executions remain
                    # the oracle, and loops/faults stay explicit exclusions.
                    objects=b''.join(struct.pack('<Q',OBJECT+0x800+(0 if case%8==3 else (off//8)%16)*32)
                                     for off in range(0,PAGE,8))
                else:
                    objects=rng.randbytes(PAGE)
                stack=bytearray(rng.randbytes(PAGE))
                struct.pack_into('<Q',stack,0x808,STOP)
                vectors=rng.randbytes(XMM_SIZE)
                uc.mem_write(OBJECT,objects);uc.mem_write(STACK,bytes(stack))
                for reg,value in zip(UC_REGS,regs):uc.reg_write(reg,value)
                uc.reg_write(ux.UC_X86_REG_RFLAGS,flags)
                for reg in range(16):
                    uc.reg_write(getattr(ux,f'UC_X86_REG_XMM{reg}'),int.from_bytes(vectors[reg*16:reg*16+16],'little'))
                visited.clear()
                try:
                    uc.emu_start(address,STOP,count=4096)
                    if uc.reg_read(ux.UC_X86_REG_RIP)!=STOP:
                        raise ValueError('step/return boundary')
                except (unicorn.UcError,ValueError)as exc:
                    reason=str(exc)
                    exclusions[reason]=exclusions.get(reason,0)+1
                    continue
                initial=INPUT_HEAD.pack(index,flags,*regs)+vectors+objects+stack
                finalregs=[uc.reg_read(reg)for reg in UC_REGS]
                finalvec=b''.join(uc.reg_read(getattr(ux,f'UC_X86_REG_XMM{r}')).to_bytes(16,'little')for r in range(16))
                result=OUTPUT_HEAD.pack(0,STOP,uc.reg_read(ux.UC_X86_REG_RFLAGS),ARITH,*finalregs)
                result+=finalvec+uc.mem_read(OBJECT,PAGE)+uc.mem_read(STACK,PAGE)
                inputs.write(initial);expected.write(result);successful+=1;total+=1
                executed.update(visited)
            insns={pc:i for a in closure for pc,i in decoded[a].instructions.items()}
            mnemonics={}
            for pc in executed:
                name=insns[pc].mnemonic
                mnemonics[name]=mnemonics.get(name,0)+1
            summaries.append({'address':entry['address'],'attempted':count,'oracle_completed':successful,
                              'executed_instruction_addresses':len(executed),
                              'mnemonics_at_executed_addresses':mnemonics,'excluded':exclusions})
    driver=Path(__file__).with_name('driver.c').read_text()
    table='\n'.join(f'    {e["symbol"]},'for e in metadata['functions'])
    driver=driver.replace('/* FUNCTION_TABLE */',table)
    driver=driver.replace('/* IMAGE_BASE */',f'UINT64_C({image.base})')
    (directory/'driver.c').write_text(driver)
    # The caller already generated private translated.c alongside manifest.
    (directory/'translated.c').write_bytes(manifest.with_suffix('.c').read_bytes())
    (directory/'runtime.h').write_bytes(Path(__file__).with_name('runtime.h').read_bytes())
    result={'input_sha256':image.sha256,'oracle':'Unicorn x86-64 '+unicorn.__version__,
            'case_seed':'0x53453634','attempted_per_function':count,'completed_cases':total,
            'input_cases_sha256':hashlib.sha256((directory/'input.bin').read_bytes()).hexdigest(),
            'functions':summaries,'host_verified':False,'android_verified':False,
            'limitations':['bounded isolated functions; no Windows or gameplay execution',
                           'oracle failures excluded, not translated-function passes',
                           'defined arithmetic flags only; no SEH or concurrency proof']}
    (directory/'oracle.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({'completed_cases':total,'functions_with_completed_cases':sum(bool(s['oracle_completed'])for s in summaries),'functions_attempted':len(summaries)}))


def check(directory,actual,output):
    metadata=json.loads((directory/'oracle.json').read_text())
    count=0;failures=[]
    with (directory/'input.bin').open('rb')as initial,(directory/'expected.bin').open('rb')as oracle,actual.open('rb')as produced:
        while True:
            expected=oracle.read(OUTPUT_SIZE)
            if not expected:break
            casein=initial.read(INPUT_SIZE);got=produced.read(OUTPUT_SIZE)
            if len(got)!=OUTPUT_SIZE:
                failures.append({'case':count,'reason':'missing/truncated result'});break
            eh=OUTPUT_HEAD.unpack_from(expected);gh=OUTPUT_HEAD.unpack_from(got)
            names=[]
            if gh[0]!=0:names.append('error')
            if gh[1]!=eh[1]:names.append('rip')
            if (gh[2]^eh[2])&(gh[3]&ARITH):names.append('defined_flags')
            names += [REG_NAMES[i].lower()for i in range(16)if gh[4+i]!=eh[4+i]]
            if got[OUTPUT_HEAD.size:OUTPUT_HEAD.size+XMM_SIZE]!=expected[OUTPUT_HEAD.size:OUTPUT_HEAD.size+XMM_SIZE]:names.append('xmm')
            if got[OUTPUT_HEAD.size+XMM_SIZE:]!=expected[OUTPUT_HEAD.size+XMM_SIZE:]:names.append('memory')
            if names:
                failure={'case':count,'function_index':INPUT_HEAD.unpack_from(casein)[0],'fields':names,
                         'expected_head':[hex(x)for x in eh],'actual_head':[hex(x)for x in gh]}
                if len(failures)<20:failures.append(failure)
            count+=1
        if produced.read(1):failures.append({'reason':'extra output'})
    passed=count==metadata['completed_cases']and not failures and count>0
    result={'passed':passed,'input_sha256':metadata['input_sha256'],'oracle':metadata['oracle'],
            'cases':count,'input_cases_sha256':metadata['input_cases_sha256'],
            'actual_sha256':hashlib.sha256(actual.read_bytes()).hexdigest(),
            'functions_with_completed_cases':sum(bool(s['oracle_completed'])for s in metadata['functions']),
            'failures':failures,'limitations':metadata['limitations']}
    output.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({k:v for k,v in result.items()if k!='failures'}))
    if not passed:raise SystemExit(1)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest='mode',required=True)
    p=sub.add_parser('prepare');p.add_argument('exe',type=Path);p.add_argument('manifest',type=Path);p.add_argument('directory',type=Path);p.add_argument('--cases',type=int,default=128)
    p=sub.add_parser('check');p.add_argument('directory',type=Path);p.add_argument('actual',type=Path);p.add_argument('--output',required=True,type=Path)
    a=parser.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.manifest,a.directory,a.cases)
    else:check(a.directory,a.actual,a.output)


if __name__=='__main__':main()
