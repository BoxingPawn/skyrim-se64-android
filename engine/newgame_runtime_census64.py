#!/usr/bin/env python3
"""Pinned, read-only NEW-game CPU/thread/EH candidate census. No execution claim.

Walk direct call/tail edges and intra-body direct CFG edges. Unresolved indirect
branches, callbacks and depth limits remain explicit. Output contains only names,
addresses and aggregate metadata, never original bytes or disassembly.
"""
import argparse
import bisect
from collections import Counter, deque
import hashlib
import json
import re
from pathlib import Path
import struct

import capstone
from capstone import x86
from pe64 import Image
from lift import Function, Unsupported
from newgame_closure64 import MAIN_SHA

ROOTS = (0x140943d00, 0x1409446e0)
THREAD_SEEDS = (0x140f21030, 0x140ccbbc0, 0x140ced040, 0x140d02a10, 0x140d029e0,
                0x140f9e780, 0x141197ce0, 0x141197ef0, 0x141326900,
                0x140653a30, 0x14064e800, 0x140cb8970, 0x140cf7b70,
                0x140e00010, 0x1405febd0, 0x14018f640, 0x140e36a30)
SYNC = ('Thread','Wait','Event','Semaphore','CriticalSection','Mutex','Sleep','Tls',
        'Fls','Fiber','APC','Timer','ConditionVariable','Processor','Affinity',
        'Interlocked','GetProcAddress','LoadLibrary')
EH = ('Cxx','C_specific','Unwind','RaiseException','Exception','setjmp','longjmp',
      'terminate','Throw','throw','RtlCapture','RtlLookup','RtlVirtual')
VOLATILE = ('rax','rcx','rdx','r8','r9','r10','r11')
from newgame_closure64 import canon


def family(ins):
    n = ins.mnemonic.removeprefix('lock ')
    if (n.startswith('f') and n not in ('fs',)) or n == 'wait': return 'x87'
    if n.startswith('v') or any(ins.reg_name(o.reg).startswith(('ymm','zmm'))
                              for o in ins.operands if o.type == x86.X86_OP_REG):
        if n.startswith(('vfm','vfnm')): return 'FMA'
        if n.startswith(('vcvtph','vcvtps2ph')): return 'F16C'
        return 'AVX_or_later'
    if n.startswith(('pcmpestr','pcmpistr')): return 'SSE4_string'
    if n in ('cmpxchg16b','cmpxchg8b'): return n.upper()
    if n in ('rdtsc','rdtscp','cpuid','xgetbv','pause'): return n.upper()
    if n.startswith('prefetch'): return 'prefetch'
    if n.startswith('movnt'): return 'non_temporal_store'
    if n in ('sfence','lfence','mfence'): return 'fence'
    if n in ('ldmxcsr','stmxcsr'): return 'MXCSR'
    if n.startswith(('round','blend','pblend','ptest','pmuldq','pmulld','packusdw',
                     'pminsd','pmaxsd','pminud','pmaxud','pminuw','pmaxuw',
                     'pinsrb','pinsrd','pinsrq','pextrb','pextrd','pextrq','insertps','extractps','dpps','dppd','mpsadbw')):
        return 'SSE4_candidate'
    return None


def inspect(im, roots, depth_limit, max_ins, seed_depths=None):
    bounds = {lo: hi for lo,hi,_ in im.unwind_ranges()}
    starts = sorted(bounds)
    imports = {int(s['iat'],16): d['dll']+'!'+s['name']
               for d in im.imports() for s in d['symbols']}
    dummy = Function.__new__(Function)
    dummy.local_indirect_targets = {}; dummy.tails = set()
    support_cache = {}
    def support(ins):
        # Operand text is retained only as an in-memory cache key, never output.
        key=(ins.mnemonic,ins.op_str,ins.addr_size,tuple(ins.prefix))
        if key not in support_cache:
            try:
                code=dummy.statement(ins)
                clean=re.sub(r'/\*.*?\*/','',code,flags=re.S).strip().lstrip('{').strip()
                status='explicit_target_stop' if clean.startswith('return c->error=SE_TARGET;') else 'explicit_trap' if clean.startswith('return c->error=SE_TRAP;') else 'emitted_profile'
                support_cache[key] = (status,None)
            except Unsupported as e:
                support_cache[key] = ('rejected',str(e))
        return support_cache[key]
    def containing(a):
        i=bisect.bisect_right(starts,a)-1
        return starts[i] if i>=0 and a<bounds[starts[i]] else None
    def imp(ins):
        if ins.mnemonic not in ('call','jmp') or not ins.operands: return None
        o=ins.operands[0]
        if o.type==x86.X86_OP_MEM and o.mem.base==x86.X86_REG_RIP:
            return imports.get(ins.address+ins.size+o.mem.disp)
        if o.type==x86.X86_OP_IMM and im.executable(o.imm):
            try:
                t=im.decode(o.imm)
                if t.mnemonic=='jmp' and t.operands[0].type==x86.X86_OP_MEM and t.operands[0].mem.base==x86.X86_REG_RIP:
                    return imports.get(t.address+t.size+t.operands[0].mem.disp)
            except ValueError: pass
        return None
    queue=deque((a,(seed_depths or {}).get(a,0),None) for a in roots); queued=set(roots)
    funcs={}; pcs=set(); opcodes=Counter(); families={}; unsupported={}; import_sites={}
    indirect=[]; limits=[]; edges=[]; thread_regs=[]; address_takes=[]; explicit_stops={}
    while queue:
        root,depth,parent=queue.popleft()
        end=bounds.get(root)
        if end is None:
            i=bisect.bisect_right(starts,root)
            end=min(root+8192,starts[i] if i<len(starts) else root+8192)
        funcs[root]={'depth':depth,'parent':hex(parent) if parent else None,'end':hex(end),'instructions':0}
        blocks=[root]; visited=set()
        def enqueue(t,site,kind):
            if not im.executable(t): return
            edges.append({'from':hex(root),'site':hex(site),'to':hex(t),'kind':kind,'depth':depth})
            if depth<depth_limit and t not in queued:
                queued.add(t); queue.append((t,depth+1,root))
        while blocks:
            pc=blocks.pop(); track={}
            while root<=pc<end and pc not in visited:
                if len(visited)>=max_ins:
                    limits.append({'function':hex(root),'reason':'instruction cap','limit':max_ins}); blocks=[]; break
                visited.add(pc)
                try: ins=im.decode(pc)
                except ValueError:
                    limits.append({'function':hex(root),'site':hex(pc),'reason':'decode failure'}); break
                m=ins.mnemonic; ops=ins.operands; nxt=pc+ins.size
                if pc not in pcs:
                    pcs.add(pc); opcodes[m]+=1
                    status,reason=support(ins)
                    if status.startswith('explicit_'):
                        row=explicit_stops.setdefault(m,{'count':0,'kind':status,'sites':[]})
                        row['count']+=1
                        if len(row['sites'])<20:row['sites'].append({'site':hex(pc),'function':hex(root),'depth':depth})
                    if status=='rejected':
                        row=unsupported.setdefault(m,{'count':0,'reasons':Counter(),'sites':[]})
                        row['count']+=1;row['reasons'][reason]+=1
                        if len(row['sites'])<20: row['sites'].append({'site':hex(pc),'function':hex(root),'depth':depth})
                    fam=family(ins)
                    if fam:
                        row=families.setdefault(fam,{'count':0,'opcodes':Counter(),'support':Counter(),'sites':[]})
                        row['count']+=1;row['opcodes'][m]+=1;row['support'][status]+=1
                        if len(row['sites'])<32:row['sites'].append({'site':hex(pc),'function':hex(root),'depth':depth,'mnemonic':m,'lifter':status})
                if m in ('call','jmp'):
                    name=imp(ins)
                    if name:
                        row=import_sites.setdefault(name,[])
                        row.append({'site':hex(pc),'function':hex(root),'depth':depth})
                        if any(s in name for s in ('CreateThread','beginthreadex')):
                            thread_regs.append({'site':hex(pc),'function':hex(root),'import':name,
                                'local_constant_args':{k:hex(v) for k,v in track.items() if k in ('rcx','rdx','r8','r9')}})
                    elif ops and ops[0].type==x86.X86_OP_IMM:
                        t=ops[0].imm
                        if m=='call' or not root<=t<end:enqueue(t,pc,m)
                        elif t not in visited:blocks.append(t)
                    else:
                        indirect.append({'site':hex(pc),'function':hex(root),'depth':depth,'kind':m})
                    if m=='jmp':break
                    for r in VOLATILE:track.pop(r,None)
                elif m.startswith('j') or m.startswith('loop'):
                    if ops and ops[0].type==x86.X86_OP_IMM:
                        t=ops[0].imm
                        if root<=t<end:blocks.append(t)
                        else:enqueue(t,pc,'conditional-tail')
                    track.clear()
                elif m in ('ret','repz ret','bnd ret','int3','ud2'):break
                elif m in ('mov','lea') and len(ops)==2 and ops[0].type==x86.X86_OP_REG:
                    dst=canon(ins.reg_name(ops[0].reg));o=ops[1];v=None
                    if m=='mov' and o.type==x86.X86_OP_IMM:v=o.imm & ((1<<64)-1)
                    elif m=='mov' and o.type==x86.X86_OP_REG:v=track.get(canon(ins.reg_name(o.reg)))
                    elif m=='lea' and o.type==x86.X86_OP_MEM and o.mem.base==x86.X86_REG_RIP:
                        v=nxt+o.mem.disp
                        if im.executable(v):address_takes.append({'site':hex(pc),'function':hex(root),'target':hex(v),'register':dst,'depth':depth})
                    if v is None:track.pop(dst,None)
                    else:track[dst]=v
                elif m=='xor' and len(ops)==2 and ops[0].type==ops[1].type==x86.X86_OP_REG and ops[0].reg==ops[1].reg:
                    track[canon(ins.reg_name(ops[0].reg))]=0
                else:
                    try:
                        _,written=ins.regs_access()
                        for r in written:track.pop(canon(ins.reg_name(r)),None)
                    except capstone.CsError:track.clear()
                pc=nxt
        funcs[root]['instructions']=len(visited)
    return {'roots':[hex(a) for a in roots],'depth_limit':depth_limit,'max_instructions_per_body':max_ins,
            'functions':{hex(k):v for k,v in sorted(funcs.items())},
            'unique_instruction_sites':len(pcs),'opcodes':dict(sorted(opcodes.items())),
            'families':families,'lifter_rejections':unsupported,'lifter_explicit_stops':explicit_stops,
            'requested_family_counts':{k:families.get(k,{}).get('count',0) for k in ('x87','AVX_or_later','FMA','F16C','SSE4_string','CMPXCHG16B','CMPXCHG8B','RDTSC','RDTSCP','CPUID','XGETBV','PAUSE','prefetch','non_temporal_store','fence','MXCSR','SSE4_candidate')},
            'imports':{k:v for k,v in sorted(import_sites.items())},
            'sync_imports':{k:v for k,v in sorted(import_sites.items()) if any(t.lower() in k.lower() for t in SYNC)},
            'eh_imports':{k:v for k,v in sorted(import_sites.items()) if any(t in k for t in EH)},
            'thread_creation_sites':thread_regs,'code_address_takes':address_takes,
            'unresolved_indirect_count':len(indirect),'unresolved_indirect':indirect[:500],
            'direct_edges_count':len(edges),'direct_edges':edges[:1000],'limits':limits}


def exception_metadata(im, functions):
    bounds={lo:(hi,u) for lo,hi,u in im.unwind_ranges()}
    import_slots={int(s['iat'],16):d['dll']+'!'+s['name'] for d in im.imports() for s in d['symbols']}
    handlers={}; flags=Counter(); malformed=[]; chained=0; funcinfos={}
    def handler_name(handler):
        static={0x14153cc84:'__GSHandlerCheck',0x14153cd00:'__GSHandlerCheck_EH'}
        if handler in static:return static[handler]
        try:
            ins=im.decode(handler);o=ins.operands[0]
            if ins.mnemonic=='jmp' and o.type==x86.X86_OP_MEM and o.mem.base==x86.X86_REG_RIP:
                return import_slots.get(ins.address+ins.size+o.mem.disp,'unclassified')
        except (ValueError,IndexError):pass
        return 'unclassified'
    for text in functions:
        root=int(text,16)
        if root not in bounds:continue
        _,u=bounds[root];visited=set();inherited=False
        try:
            for depth in range(33):
                if u in visited:raise ValueError('cyclic unwind metadata')
                visited.add(u);h=im.read(u,4);fl=h[0]>>3
                if depth==0:flags[str(fl)]+=1
                if h[0]&7 != 1:raise ValueError('unsupported unwind version')
                end=u+4+((h[2]+1)&~1)*2
                if fl&4:
                    if depth==0:chained+=1
                    inherited=True;u=im.base+struct.unpack('<I',im.read(end+8,4))[0];continue
                if fl&3:
                    handler=im.base+struct.unpack('<I',im.read(end,4))[0]
                    row=handlers.setdefault(hex(handler),{'functions':0,'direct_functions':0,'chained_functions':0,'examples':[],'name':handler_name(handler)})
                    row['functions']+=1;row['chained_functions' if inherited else 'direct_functions']+=1
                    if len(row['examples'])<12:row['examples'].append(text)
                    if row['name'].endswith('__CxxFrameHandler3') or row['name']=='__GSHandlerCheck_EH':
                        fi=im.base+struct.unpack('<I',im.read(end+4,4))[0]
                        if fi not in funcinfos:
                            fields=struct.unpack('<10I',im.read(fi,40))
                            if not 0x19930520<=fields[0]<=0x19930522:raise ValueError('unknown FuncInfo magic')
                            if fields[1]>4096 or fields[3]>256:raise ValueError('FuncInfo bounds')
                            acts=[];catches=[]
                            for j in range(fields[1]):
                                state,action=struct.unpack('<iI',im.read(im.base+fields[2]+8*j,8))
                                if action:acts.append(hex(im.base+action))
                            for j in range(fields[3]):
                                t=struct.unpack('<3i2I',im.read(im.base+fields[4]+20*j,20))
                                if t[3]>256:raise ValueError('catch count')
                                for k in range(t[3]):
                                    ht=struct.unpack('<5I',im.read(im.base+t[4]+20*k,20))
                                    catches.append(hex(im.base+ht[3]))
                            funcinfos[fi]={'address':hex(fi),'states':fields[1],'try_blocks':fields[3],
                                'unwind_actions':acts,'catch_funclets':catches}
                break
            else:raise ValueError('unwind chain depth')
        except (ValueError,struct.error) as e:malformed.append({'function':text,'reason':str(e)})
    tls=im.pe.DIRECTORY_ENTRY_TLS.struct if hasattr(im.pe,'DIRECTORY_ENTRY_TLS') else None
    callbacks=[]
    if tls and tls.AddressOfCallBacks:
        for j in range(64):
            v=struct.unpack('<Q',im.read(tls.AddressOfCallBacks+8*j,8))[0]
            if not v:break
            callbacks.append(hex(v))
    return {'unwind_flag_distribution':flags,'chained_entries':chained,'effective_handlers':handlers,
        'unique_funcinfos':len(funcinfos),'unique_try_blocks':sum(r['try_blocks'] for r in funcinfos.values()),
        'unique_unwind_action_targets':len({a for r in funcinfos.values() for a in r['unwind_actions']}),
        'unique_catch_funclet_targets':len({a for r in funcinfos.values() for a in r['catch_funclets']}),
        'funcinfo_examples':list(funcinfos.values())[:32],'malformed':malformed,'image_tls_callbacks':callbacks,
        'note':'Effective handlers include chained metadata. Handler registration, cleanup and catch targets are not throwing/unwinding/execution proof. TLS callbacks are image-wide.'}


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('exe',type=Path);p.add_argument('--out',type=Path,required=True)
    p.add_argument('--depth',type=int,default=6);p.add_argument('--max-instructions',type=int,default=8192)
    p.add_argument('--thread-depth',type=int,default=2)
    p.add_argument('--closure-functions',type=Path,help='optional prior broad closure address/depth index')
    a=p.parse_args();im=Image(a.exe)
    if im.sha256!=MAIN_SHA:raise SystemExit('pinned image SHA mismatch')
    source=Path(__file__).resolve().parent
    files=['lift.py','runtime.h','misc2_64.h','thread_misc64.h']+[p.name for p in sorted(source.glob('lift_ext_*.py'))]
    report={'schema':'se64-newgame-runtime-census-v1','image_sha256':im.sha256,
        'capstone_version':capstone.__version__,
        'tool_sha256':hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
        'lifter_source_sha256':{name:hashlib.sha256((source/name).read_bytes()).hexdigest() for name in files},
        'method':'direct-call/tail BFS plus intra-body direct CFG; unwind bounds; no indirect target invention',
        'observed_execution':False,'prefix_or_menu_exercised_status':'unknown: no instruction execution trace used; generated bodies are not coverage',
        'newgame':inspect(im,ROOTS,a.depth,a.max_instructions),
        'thread_candidate_subtrees':inspect(im,THREAD_SEEDS,a.thread_depth,a.max_instructions)}
    if a.closure_functions:
        seeds={int(k,16):v for k,v in json.loads(a.closure_functions.read_text()).items()}
        broad=inspect(im,sorted(seeds),-1,a.max_instructions,seeds)
        broad['depth_limit']=None
        report['broad_closure_index_sha256']=hashlib.sha256(a.closure_functions.read_bytes()).hexdigest()
        broad['root_source']='prior depth-limited linear closure function index; CFG census per candidate body, no extra inter-body traversal'
        broad['roots_count']=len(broad.pop('roots'))
        report['broad_candidate_bodies']=broad
        report['broad_exception_metadata']=exception_metadata(im,broad['functions'])
    report['exception_metadata']=exception_metadata(im,report['newgame']['functions'])
    report['contract_sources']={
        'CPU_profile_and_stops':'check_newgame_cpu64.c + check_newgame_cpu64.py',
        'thread_policy':'check_thread_policy64.c',
        'x87_existing':'check_x87_64.c',
        'MXCSR_existing':'check_liftops_64.py',
        'SSE4_PMULLD_existing':'simdint_cases.py',
        'wait_all_existing':'check_wait_multi64.c + check_wait_multi_cross64.c',
        'EH_metadata_existing':'check_eh_origimage64.c',
        'EH_runtime_existing':'check_cxx_dispatch64.c + check_eh_glue64.c + check_seh_runtime64.c',
        'note':'File references are not assertions that every listed contract ran during this census.'}
    report['limits']=['Reachability overapproximates feasible paths; indirect calls/jump tables and registration edges are incomplete.',
        'Unwind fragments and leaf fallback are not a complete function map.',
        'No Helgen-specific scene start, first cell load, thread scheduling, or original execution proved.',
        'CPU family classification is mnemonic-based; lifter acceptance is code generation, not semantic conformance.',
        'No redist DLL, runtime-generated code, dynamically resolved API, or script bytecode census.']
    for key in ('newgame','thread_candidate_subtrees','broad_candidate_bodies'):
        if key not in report:continue
        r=report[key]
        r['code_address_takes_count']=len(r['code_address_takes'])
        r['code_address_takes']=r['code_address_takes'][:1000]
        r['imports_site_counts']={k:len(v) for k,v in r['imports'].items()}
        r['imports']={k:v[:64] for k,v in r['imports'].items()}
    a.out.write_text(json.dumps(report,indent=1)+'\n')
    n=report['newgame'];print(json.dumps({'functions':len(n['functions']),'instructions':n['unique_instruction_sites'],
        'rejected_opcodes':{k:v['count'] for k,v in n['lifter_rejections'].items()},
        'families':{k:v['count'] for k,v in n['families'].items()},'indirect':n['unresolved_indirect_count'],'limits':len(n['limits'])}))

if __name__=='__main__':main()
