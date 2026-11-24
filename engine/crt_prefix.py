#!/usr/bin/env python3
"""Original CRT prefix/CPU init/startup locks against a bounded x86-64 oracle.

Private original-code generation. The whole entry stops at _initterm_e; the
initializer bodies are NOT skipped or counted as implemented. Feature profiles
are deterministic test providers, not a claim of complete SSE/AVX support.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import re
import struct
import time

import capstone
from capstone import x86
import unicorn
from unicorn import x86_const as ux
from differential import UC_REGS, ARITH
from lift import Function, constant, EXTENSION_HEADERS
from loader import LoadedImage
from pe64 import Image

STACK=0x300000000
TEB=0x400000000
STOP=0x7000000000
MASK=(1<<64)-1
# Addresses are for the supplied, hashed GOG executable; reject other layouts.
CRT=0x14153c6e8
ACQUIRE=0x14153b8dc
RELEASE=0x14153bc08
CPU_INIT=0x14153c458
ENABLE=0x142037cc4
OWNER=0x1435f19d0


def cpuid(profile,leaf):
    n=profile&7
    if leaf==0:return (1 if n in (0,3) else 7,0x68747541 if n==3 else 0x756e6547,
                       0x444d4163 if n==3 else 0x6c65746e,0x69746e65 if n==3 else 0x49656e69)
    if leaf==1:return (0x106c0 if n==1 else 0x30660 if n==2 else 0x663,0,
                       ((1<<20)if n>=4 else 0)|(((1<<27)|(1<<28))if n>=5 else 0),0x078bfbff)
    if leaf==7 and n==7:return (0,(1<<9)|(1<<5),0,0)
    return (0,0,0,0)


def prepare(exe,directory,count,initializers=False,synchronization=False,initializer_stage=None,entry_only=False,discovery_only=False,discovery_patch_gate=False):
    if discovery_patch_gate and not discovery_only:raise ValueError('provider patch gate is discovery-only, never native verification')
    if discovery_only and (not initializers or not entry_only or count!=1):raise ValueError("discovery requires exactly one original cold entry")
    im=Image(exe)
    if im.sha256!='9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f':
        raise ValueError('CRT slice requires the recorded GOG image')
    bounds={lo:hi for lo,hi,_ in im.unwind_ranges()}
    addresses=[im.entry,0x14153d9dc,CRT,ACQUIRE,RELEASE,CPU_INIT,0x14153ce60,0x14153ba48,0x14154e1b0,0x14154e1bc,0x14153dfec]
    functions=[]
    for a in addresses:
        # CRT cold paths may be separate unwind fragments. Follow their bounded
        # reachable CFG, rather than treating a .pdata fragment as a function.
        end=None if a in (CRT,CPU_INIT) else bounds.get(a)
        try: functions.append(Function(im,a,end,max_instructions=256,allow_calls=True,allow_indirect_calls=True,allow_tail=True))
        except ValueError as error:raise ValueError(f'{a:#x}: {error}')from error
    extra_roots=[]
    if initializers:
        import importlib
        stage=importlib.import_module(initializer_stage or ('win_initializers' if synchronization else 'crt_initializers'))
        extra_roots=stage.extend(im,functions)
        Oracle,driver_extra,BOUNDARY=stage.Oracle,stage.driver_extra,stage.BOUNDARY
        CRT_BASE,CRT_SIZE=stage.BASE,stage.SIZE
    # Validate the two original global addresses from decoded operands.
    guard=next(f for f in functions if f.address==ACQUIRE)
    lock=next(i for i in guard.instructions.values()if i.mnemonic=='lock cmpxchg')
    if lock.address+lock.size+lock.operands[0].mem.disp!=OWNER:raise ValueError('lock layout changed')
    helper=next(f for f in functions if f.address==0x14153ce60)
    test=next(i for i in helper.instructions.values()if i.mnemonic=='cmp')
    if test.address+test.size+test.operands[0].mem.disp!=ENABLE:raise ValueError('enable layout changed')
    loaded=LoadedImage(im);bindings=loaded.bind_imports()
    if initializers and hasattr(stage,'prepare_image'):stage.prepare_image(loaded)
    boundary=BOUNDARY if initializers else next(int(b['thunk'],16)for b in bindings if b['name']=='_initterm_e')
    services={'GetSystemTimeAsFileTime':0,'GetCurrentThreadId':1,'GetCurrentProcessId':2,'QueryPerformanceCounter':3,'QueryPerformanceFrequency':4,'GetCurrentThread':5}
    imports={int(b['thunk'],16):services[b['name']]for b in bindings if b['name']in services and b['dll'].lower()=='kernel32.dll'}
    uc=unicorn.Uc(unicorn.UC_ARCH_X86,unicorn.UC_MODE_64)
    uc.mem_map(im.base,(len(loaded.data)+4095)//4096*4096);uc.mem_write(im.base,bytes(loaded.data))
    uc.mem_map(STACK,16384);uc.mem_map(TEB,4096);uc.mem_map(0x7001000000,16384)
    extra=Oracle(im,uc,bindings,functions)if initializers else None
    globals_={ENABLE&~7,OWNER}
    if extra:globals_.update(extra.extra_globals)
    for f in functions:
        for ins in f.instructions.values():
            for index,operand in enumerate(ins.operands):
                # Capstone 5 marks MOVUPS memory destinations READ on this
                # binary. Its explicit move destination is a write regardless.
                writes=bool(operand.access&capstone.CS_AC_WRITE)or(index==0 and ins.mnemonic.startswith('mov'))
                if operand.type==x86.X86_OP_MEM and operand.mem.base==x86.X86_REG_RIP and writes:
                    address=ins.address+ins.size+operand.mem.disp
                    globals_.update(range(address&~7,((address+operand.size+7)//8)*8,8))
    globals_=sorted(globals_)
    roots=[im.entry,CPU_INIT,ACQUIRE,RELEASE]+extra_roots
    if entry_only:roots=[im.entry]
    global_words=set(globals_)
    # Bulk reset contiguous tracked regions. Large original arrays must not
    # require one Python/Unicorn call for every individual eight-byte word.
    spans=[]
    for a in globals_:
        if spans and spans[-1][1]==a:spans[-1][1]=a+8
        else:spans.append([a,a+8])
    resets=[(a,bytes(loaded.data[a-im.base:b-im.base]))for a,b in spans]
    directory.mkdir(parents=True,exist_ok=True)
    if discovery_only:
        (directory/'DISCOVERY_ONLY_DO_NOT_BUILD.json').write_text(json.dumps({'discovery_only':True,'native_verified':False,'input_sha256':im.sha256,'scope':'original Unicorn path hints only; reached code is NOT necessarily admitted by native lifter; no native oracle or executable coverage proof'},indent=2)+'\n')
    (directory/'image.bin').write_bytes(loaded.data)
    bodies='\n'.join(f.emit()for f in functions)+'\n'
    headers=sorted(h for h,markers in EXTENSION_HEADERS.items()
                   if any(marker in bodies for marker in markers))
    (directory/'translated.c').write_text('#include "runtime.h"\n'+
        ''.join(f'#include "{h}"\n'for h in headers)+bodies)
    # Cold-prefix builds need the same helper closure as normal lifted bodies.
    # Keep quoted transitive dependencies beside the generated translation.
    pending=list(headers);staged=set()
    while pending:
        name=pending.pop()
        if name in staged:continue
        original=Path(__file__).parent/name
        data=original.read_bytes();destination=directory/name
        destination.parent.mkdir(parents=True,exist_ok=True);destination.write_bytes(data)
        staged.add(name)
        pending.extend(dep for dep in re.findall(r'^\s*#\s*include\s+"([^"\n]+)"',data.decode(),re.M)
                       if (Path(__file__).parent/dep).is_file())
    driver=Path(__file__).with_name('crt_prefix_driver.c').read_text()
    constants={'IMAGE_BASE':im.base,'ACQUIRE':ACQUIRE,'RELEASE':RELEASE,'ENABLE':ENABLE,'OWNER':OWNER}
    driver=driver.replace('/* CONSTANTS */','\n'.join(f'#define {k} {constant(v)}'for k,v in constants.items()))
    driver=driver.replace('/* GLOBALS */',','.join(constant(a)for a in globals_)).replace('/* ROOTS */',','.join(constant(a)for a in roots))
    dispatch=[f'case {constant(f.address)}:return {f.name}(c);'for f in functions if f.address!=boundary]
    dispatch +=[f'case {constant(a)}:return se_startup_import(c,&p,{kind});'for a,kind in imports.items()]
    if extra:dispatch+=extra.dispatch_lines();driver=driver_extra(driver)
    (directory/'driver.c').write_text(driver.replace('/* DISPATCH */','\n'.join(dispatch)))
    for name in ('runtime.h','thread64.h','abi.h','platform_posix.h'):
        (directory/name).write_bytes(Path(__file__).with_name(name).read_bytes())
    if extra:
        for name in ('crt.h','check_crt.c'):(directory/name).write_bytes(Path(__file__).with_name(name).read_bytes())
        for name in getattr(stage,'support_files',()):
            (directory/name).write_bytes(Path(__file__).with_name(name).read_bytes())
        if synchronization:
            for name in ('win64.h','check_win64.c'):(directory/name).write_bytes(Path(__file__).with_name(name).read_bytes())
    instruction_budget=getattr(stage,'instruction_budget',4096)if initializers else 4096
    if not 0<instruction_budget<=96000000:raise ValueError('invalid bounded instruction budget')
    if instruction_budget!=4096:
        path=directory/'driver.c';path.write_text(path.read_text().replace('c.step_limit=4096;',f'c.step_limit={instruction_budget};'))
    current=[];executed=set();writes=set();cpuid_leaves=set();xgetbv_profiles=set();hits=set()
    import_names={int(b['thunk'],16):b['name']for b in bindings}
    decoded={ins.address:ins for f in functions for ins in f.instructions.values()}
    untranslated={pc:reason for f in functions for pc,reason in f.untranslated.items()}
    (directory/'untranslated-sites.json').write_text(json.dumps({hex(pc):reason for pc,reason in sorted(untranslated.items())},indent=2)+'\n')
    native_roots={f.address for f in functions};last_instruction=[None];discovery_instruction_count=[0];provider_patches=[]
    discovered_targets={}
    def save_discovery(status):
        if discovery_only:
            (directory/'discovered-original-targets.json').write_text(json.dumps({'status':status,'native_verified':False,'discovery_only':True,'input_sha256':im.sha256,'targets':list(map(hex,sorted(discovered_targets))),'observations':list(discovered_targets.values()),'limitations':['path discovery is not native lifter verification','separate strict cold oracle plus native HOST/ARM execution still required']},indent=2)+'\n')
    def hook(cpu,address,_size,_data):
        if discovery_patch_gate:discovery_instruction_count[0]+=1
        executed.add(address)
        if im.executable(address):
            ins=decoded.get(address)
            if ins is None and discovery_only:
                ins=im.decode(address);decoded[address]=ins
                if hasattr(extra,'divisions')and ins.mnemonic=='divss':extra.divisions[address]=ins
                if hasattr(extra,'fp_instructions'):
                    import timer_cpp as fp_stage
                    if ins.mnemonic in fp_stage.OPS:extra.fp_instructions[address]=ins
            if ins is None:
                prev=last_instruction[0];caller=f' from {prev.address:#x}'if prev is not None else ''
                raise AssertionError(f'original reached untranslated instruction {address:#x}'+caller)
            if address in untranslated:raise AssertionError(f'original reached unsupported instruction {address:#x}: {untranslated[address]}')
            prev=last_instruction[0]
            indirect=prev is not None and prev.mnemonic in ('call','jmp')and prev.operands[0].type!=x86.X86_OP_IMM
            # Discovery must also retain newly reached DIRECT callees. The
            # initial WinMain closure is deliberately bounded; collecting
            # indirect targets alone misses later actual startup calls.
            discovered_direct=discovery_only and prev is not None and prev.mnemonic=='call'and prev.operands[0].type==x86.X86_OP_IMM and prev.operands[0].imm==address
            if (indirect or discovered_direct)and address not in native_roots:
                if discovery_only:
                    if len(discovered_targets)>=1024:raise AssertionError('bounded path-discovery target limit')
                    discovered_targets[address]={'target':hex(address),'from':hex(prev.address),'instruction':prev.mnemonic,'indirect':indirect,'native_verified':False};native_roots.add(address)
                    if hasattr(extra,'native_roots'):extra.native_roots.add(address)
                    save_discovery('collecting_original_path_hints_only')
                else:raise AssertionError(f'original indirect target lacks native entry {address:#x} from {prev.address:#x}')
            last_instruction[0]=ins
        else:last_instruction[0]=None
        if extra and extra.hook(address):return
        if address in import_names and address not in imports:
            name=import_names[address];registers={reg:hex(cpu.reg_read(getattr(ux,'UC_X86_REG_'+reg)))for reg in('RCX','RDX','R8','R9','RSP')}
            details={'name':name,'address':hex(address),'register_arguments':registers}
            if name=='GetFileAttributesExA':
                try:
                    path=cpu.reg_read(ux.UC_X86_REG_RCX);text=bytearray()
                    for offset in range(260):
                        byte=cpu.mem_read(path+offset,1)[0]
                        if not byte:break
                        text.append(byte)
                    else:raise ValueError('path exceeds bounded ANSI profile')
                    details['path_argument']=text.decode('ascii','backslashreplace')
                except Exception as error:details['path_probe_error']=type(error).__name__
            if name.startswith('__stdio_common_'):
                try:
                    fmt=cpu.reg_read(ux.UC_X86_REG_R9);text=bytearray()
                    for offset in range(256):
                        byte=cpu.mem_read(fmt+offset,1)[0]
                        if not byte:break
                        text.append(byte)
                    rsp=cpu.reg_read(ux.UC_X86_REG_RSP);va=int.from_bytes(cpu.mem_read(rsp+48,8),'little')
                    details.update(format=text.decode('ascii','backslashreplace'),locale=hex(int.from_bytes(cpu.mem_read(rsp+40,8),'little')),va_list=hex(va),argument_slots=[hex(int.from_bytes(cpu.mem_read(va+i*8,8),'little'))for i in range(8)])
                except Exception as error:details['probe_error']=type(error).__name__
            details['float_register_arguments']={name:hex(cpu.reg_read(getattr(ux,'UC_X86_REG_'+name)))for name in('XMM0','XMM1')}
            try:
                rsp=cpu.reg_read(ux.UC_X86_REG_RSP);details['caller_return']=hex(int.from_bytes(cpu.mem_read(rsp,8),'little'));details['stack_argument_slots_5_to_8']=[hex(int.from_bytes(cpu.mem_read(rsp+40+8*i,8),'little'))for i in range(4)]
            except Exception as error:details['stack_probe_error']=type(error).__name__
            if extra:details['callback_progress']={'completed':len(extra.completed),'active':[hex(f['active'])for f in extra.frames if'active'in f]}
            if extra:
                for trace in ('attribute_calls','token_calls','wall_time_calls','random_calls','system_info_calls','module_load_calls','proc_lookups','platform_cs_calls','stack_clears'):
                    if hasattr(extra,trace):details['previous_'+trace]=getattr(extra,trace)
            (directory/'unsupported-service.json').write_text(json.dumps(details,indent=2)+'\n')
            save_discovery('stopped_at_unimplemented_service_'+name)
            raise AssertionError(f'unimplemented service {name} at {address:#x}')
        ins=decoded.get(address)
        if ins is None and im.executable(address):ins=im.decode(address);decoded[address]=ins
        if ins and ins.mnemonic in ('cpuid','xgetbv'):
            if ins.mnemonic=='cpuid':
                leaf=cpu.reg_read(ux.UC_X86_REG_EAX);cpuid_leaves.add(leaf);values=cpuid(current[1],leaf)
                for reg,value in zip((ux.UC_X86_REG_RAX,ux.UC_X86_REG_RBX,ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX),values):cpu.reg_write(reg,value)
            else:
                if cpu.reg_read(ux.UC_X86_REG_ECX):raise AssertionError('unsupported XCR index')
                xgetbv_profiles.add(current[1]);cpu.reg_write(ux.UC_X86_REG_RAX,2 if current[1]==5 else 6);cpu.reg_write(ux.UC_X86_REG_RDX,0)
            cpu.reg_write(ux.UC_X86_REG_RIP,address+ins.size)
        if address in imports:
            kind=imports[address];hits.add(kind);seed=current[5]
            if kind==5:
                # The original prefix now resolves this import from its actual
                # worker setup.  Windows' pseudo handle is caller-relative and
                # has the same full-width value on the single Unicorn thread.
                result=0xffffffffffffffff-1
            elif kind in (0,3,4):
                value=1000000000 if kind==4 else seed^(0x1234567812345678 if kind==0 else 0x8765432187654321)
                cpu.mem_write(cpu.reg_read(ux.UC_X86_REG_RCX),struct.pack('<Q',value));result=0 if kind==0 else 1
            else:result=(seed if kind==1 else seed>>32)&0xffffffff
            cpu.reg_write(ux.UC_X86_REG_RAX,result)
            rsp=cpu.reg_read(ux.UC_X86_REG_RSP);resume=struct.unpack('<Q',cpu.mem_read(rsp,8))[0]
            cpu.reg_write(ux.UC_X86_REG_RSP,rsp+8);cpu.reg_write(ux.UC_X86_REG_RIP,resume)
    def write_hook(_cpu,_access,address,size,_value,_data):
        if STACK<=address and address+size<=STACK+16384:return
        if TEB<=address and address+size<=TEB+4096:return
        if extra and CRT_BASE<=address and address+size<=CRT_BASE+CRT_SIZE:return
        # An observed-image-page stage validates writable-section bounds and
        # serializes complete pages. Its O(1) coverage avoids a linear search
        # through thousands of page intervals for every array-constructor store.
        if extra and hasattr(extra,'serialized_image_write')and extra.serialized_image_write(address,size):return
        # Additional stage regions must also be serialized in full by tail().
        if extra and any(lo<=address and address+size<=hi for lo,hi in getattr(extra,'additional_memory',())):return
        for a in range(address,address+size):
            if a&~7 not in global_words:raise AssertionError(f'untracked write {a:#x} at original RIP {uc.reg_read(ux.UC_X86_REG_RIP):#x}')
            writes.add(a)
    uc.hook_add(unicorn.UC_HOOK_CODE,hook)
    uc.hook_add(unicorn.UC_HOOK_MEM_WRITE,write_hook)
    rng=random.Random(0x4352543634);counts=[0]*len(roots)
    with (directory/'input.bin').open('wb')as inputs,(directory/'expected.bin').open('wb')as expected:
        for case in range(count):
            root=case%len(roots);profile=(case//len(roots))%8;enabled=(case//(len(roots)*8))%2
            owner=0 if root<2 or (case//64)%2==0 else STACK+16384
            nested=(case//128)%2;seed=rng.getrandbits(64)
            # Prefix starts from original static data, never forced CRT success.
            if root==0:
                enabled=struct.unpack('<I',im.read(ENABLE,4))[0];owner=struct.unpack('<Q',im.read(OWNER,8))[0]
            current[:]=[root,profile,enabled,owner,nested,seed]
            for a,data in resets:uc.mem_write(a,data)
            uc.mem_write(ENABLE,struct.pack('<I',enabled));uc.mem_write(OWNER,struct.pack('<Q',owner))
            stack=bytearray(16384);struct.pack_into('<Q',stack,0x2008,STOP);uc.mem_write(STACK,bytes(stack))
            teb=bytearray(4096)
            for offset,value in ((0,MASK),(8,STACK+16384),(16,STACK),(0x30,TEB),(0x58,TEB+0x100)):struct.pack_into('<Q',teb,offset,value)
            uc.mem_write(TEB,bytes(teb));uc.reg_write(ux.UC_X86_REG_GS_BASE,TEB)
            if extra:extra.fixture_thread_id=seed&0xffffffff;extra.fixture_profile=profile;extra.setup()
            for i,reg in enumerate(UC_REGS):uc.reg_write(reg,(seed+i*0x9e3779b97f4a7c15)&MASK)
            uc.reg_write(ux.UC_X86_REG_RAX,0);uc.reg_write(ux.UC_X86_REG_RCX,nested)
            uc.reg_write(ux.UC_X86_REG_RSP,STACK+0x2008);uc.reg_write(ux.UC_X86_REG_RFLAGS,2)
            uc.reg_write(ux.UC_X86_REG_MXCSR,0x1f80)
            stop=boundary if root==0 else STOP
            last_instruction[0]=None;discovery_instruction_count[0]=0
            try:
                resume=roots[root]
                while True:
                    remaining=instruction_budget-discovery_instruction_count[0]if discovery_patch_gate else instruction_budget
                    if remaining<=0:break
                    try:
                        uc.emu_start(resume,stop,count=remaining)
                        break
                    except AssertionError as error:
                        if not discovery_patch_gate:raise
                        if len(provider_patches)>=128:raise AssertionError('bounded discovery provider patch limit')from error
                        resume=uc.reg_read(ux.UC_X86_REG_RIP)
                        status={'discovery_only':True,'native_verified':False,'PC':hex(resume),'reason':str(error),'instruction_count':discovery_instruction_count[0],'applied_patches':provider_patches,'patch_request_file':'discovery-resume.py','original_children_executed':0}
                        (directory/'waiting-for-provider.json').write_text(json.dumps(status,indent=2)+'\n')
                        def executable_digest():
                            digest=hashlib.sha256()
                            for lo,hi in im.code:digest.update(uc.mem_read(lo,hi-lo))
                            return digest.hexdigest()
                        before=executable_digest();patch=directory/'discovery-resume.py';deadline=time.monotonic()+900
                        while not patch.exists():
                            if time.monotonic()>deadline:raise AssertionError('discovery provider patch wait timed out; state was not a native proof')from error
                            time.sleep(0.25)
                        code=patch.read_bytes()
                        if len(code)>65536:raise AssertionError('bounded discovery provider patch size')
                        # Trusted local agent-authored provider adaptation only.
                        # Executable PE bytes must remain completely unchanged.
                        namespace={'extra':extra,'uc':uc,'image':im,'bindings':bindings,'directory':directory}
                        exec(compile(code,str(patch),'exec'),namespace,namespace)
                        if executable_digest()!=before:raise AssertionError('provider patch changed original executable bytes')
                        applied=directory/f'discovery-applied-{len(provider_patches):03d}.py';patch.rename(applied)
                        provider_patches.append({'path':applied.name,'sha256':hashlib.sha256(code).hexdigest(),'PC':hex(resume),'reason':str(error),'executable_bytes_unchanged':True})
                        (directory/'discovery-provider-patches.json').write_text(json.dumps({'discovery_only':True,'native_verified':False,'patches':provider_patches},indent=2)+'\n')
                        (directory/'waiting-for-provider.json').unlink()
            except unicorn.UcError as error:
                raise AssertionError(f'case {case} root {roots[root]:#x} stopped at {uc.reg_read(ux.UC_X86_REG_RIP):#x}: {error}')from error
            if uc.reg_read(ux.UC_X86_REG_RIP)!=stop:
                pc=uc.reg_read(ux.UC_X86_REG_RIP)
                details={'status':'original_budget_stop_not_a_prefix_proof','PC':hex(pc),'instruction_budget':instruction_budget,'completed_callbacks':len(extra.completed)if extra else 0,'last_completed':list(map(hex,extra.completed[-8:]))if extra else [],'active_callbacks':[hex(f['active'])for f in extra.frames if'active'in f]if extra else [],'registers':{name:hex(uc.reg_read(getattr(ux,'UC_X86_REG_'+name)))for name in('RAX','RBX','RCX','RDX','RSI','RDI','RBP','RSP')}}
                # This exact observed loop follows node+8 until NULL. Inspect
                # the current immutable guest chain, never skip/modify it.
                if 0x14018cadd<=pc<=0x14018cb01:
                    address=uc.reg_read(ux.UC_X86_REG_RSI);seen={};sample=[];chain_error=None
                    for index in range(100000):
                        if not address:break
                        if address in seen:chain_error={'cycle_address':hex(address),'first_index':seen[address]};break
                        seen[address]=index
                        try:data,nxt=struct.unpack('<2Q',uc.mem_read(address,16))
                        except Exception as error:chain_error={'read_error':type(error).__name__,'address':hex(address)};break
                        if index<8:sample.append({'node':hex(address),'data':hex(data),'next':hex(nxt)})
                        address=nxt
                    else:chain_error={'bounded_chain_limit':100000}
                    details['current_linked_list']={'nodes':len(seen),'terminates_at_NULL':not address,'diagnostic':chain_error,'first8':sample,'current_RDI_index':seen.get(uc.reg_read(ux.UC_X86_REG_RDI))}
                if extra and hasattr(extra,'math_calls'):details['math_service_calls']=extra.math_calls
                (directory/'original-budget-stop.json').write_text(json.dumps(details,indent=2)+'\n')
                raise AssertionError(f'original did not reach boundary: RIP={pc:#x}, budget={instruction_budget}; diagnostic saved')
            if extra and root==0 and extra.completed!=extra.expected_completed:raise AssertionError('original initializer callbacks not completed in order')
            header=[3 if root==0 else 0,stop,uc.reg_read(ux.UC_X86_REG_RFLAGS),ARITH]
            header +=[uc.reg_read(r)for r in UC_REGS]
            for lo,hi in spans:
                header.extend(struct.unpack('<'+'Q'*((hi-lo)//8),uc.mem_read(lo,hi-lo)))
            expected.write(struct.pack('<'+'Q'*len(header),*header)+uc.mem_read(STACK,16384)+uc.mem_read(TEB,4096)+(extra.tail()if extra else b''))
            inputs.write(struct.pack('<6Q',*current));counts[root]+=1
    if discovery_only:
        save_discovery('reached_requested_boundary_discovery_only')
        return {'discovery_only':True,'native_verified':False,'stop_address':hex(boundary)}
    if extra and hasattr(stage,'finalize_driver'):stage.finalize_driver(directory)
    data={'input_sha256':im.sha256,'cases':count,'roots':list(map(hex,roots)),'cases_by_root':counts,
          'stop_address':hex(boundary),'expected_prefix_stop':stage.STOP_DESCRIPTION if extra else 'explicit SE_TARGET at _initterm_e, before initializers',
          'dynamic_instruction_budget':instruction_budget,'functions_generated':len(functions),'executed_instructions':len(executed),
          'executed_address_count_scope':'legacy count includes service/adapter addresses',
          'executed_original_instruction_addresses':sum(im.executable(a)for a in executed),
          'executed_service_or_adapter_addresses':sum(not im.executable(a)for a in executed),
          'untranslated_instruction_site_count':len(untranslated),'function_bodies_with_untranslated_stops':sum(bool(f.untranslated)for f in functions),
          'original_oracle_rejects_reached_untranslated_stops':True,
          'tracked_globals':list(map(hex,globals_))if len(globals_)<=4096 else [],
          'tracked_global_ranges':[[hex(a),hex(b)]for a,b in spans],'tracked_global_words':len(globals_),
          'original_written_bytes':len(writes),'record_size':(20+len(globals_))*8+16384+4096+(extra.tail_size if extra else 0),
          'record_tail_bytes':20480+(extra.tail_size if extra else 0),
          'cpuid_test_profiles':min(8,(count+len(roots)-1)//len(roots)),'cpuid_leaves_executed':sorted(cpuid_leaves),'xgetbv_profiles_executed':sorted(xgetbv_profiles),
          'oracle':'Unicorn x86-64 '+unicorn.__version__,'services_executed':len(hits),'startup_api_names_executed':sorted(name for name,kind in services.items()if kind in hits),
          'limitations':['not game boot or complete CRT','CPU feature values are identical injected test providers, not AVX implementation',
                         'thread concurrency tested separately; original oracle cases are single-threaded',
                         'minimal TEB/static TLS vector wiring; no TLS callback execution','unaligned atomics explicitly rejected']}
    if extra:
        data.update(crt_imports_executed=sorted(extra.service_hits),original_callbacks_completed=list(map(hex,sorted(extra.all_completed))),
                    sequential_original_initializers_completed=list(map(hex,extra.expected_completed)),xmm_registers_compared=16,
                    crt_guest_memory_compared=CRT_SIZE,service_semantics='injected startup contracts, NOT execution of the original Windows UCRT DLL')
        data['limitations']+=['stateful CRT providers are compared with independent Python contract fixtures, not original UCRT bytes',
                              'SList 16-byte header and locale configuration state only; no SList operations or locale conversion backend',
                              'no wildcard argument expansion; argv/env supplied explicitly by the embedding platform',
                              stage.FRONTIER_DESCRIPTION]
    else:data['first_initializer_import']=hex(boundary)
    (directory/'oracle.json').write_text(json.dumps(data,indent=2)+'\n');print(json.dumps(data))


def check(directory,actual,output):
    if(directory/'DISCOVERY_ONLY_DO_NOT_BUILD.json').exists():raise ValueError('path-discovery hints cannot serve as a native verification oracle')
    meta=json.loads((directory/'oracle.json').read_text());size=meta['record_size'];header_size=size-meta.get('record_tail_bytes',20480)
    failures=[];n=0
    with (directory/'expected.bin').open('rb')as gold,actual.open('rb')as got:
        while True:
            e=gold.read(size)
            if not e:break
            a=got.read(size)
            if len(a)!=size:failures.append({'case':n,'reason':'truncated'});break
            eh=struct.unpack_from('<'+'Q'*(header_size//8),e);ah=struct.unpack_from('<'+'Q'*(header_size//8),a)
            if eh[:2]!=ah[:2]or (eh[2]^ah[2])&ah[3]&ARITH or eh[4:]!=ah[4:]or e[header_size:]!=a[header_size:]:
                if len(failures)<8:failures.append({'case':n,'expected':list(map(hex,eh)),'actual':list(map(hex,ah)),
                                                 'memory_equal':e[header_size:]==a[header_size:]})
            n+=1
        if got.read(1):failures.append({'reason':'extra output'})
    result=dict(meta,passed=n==meta['cases']and n>0 and not failures,compared=n,failures=failures,
                actual_sha256=hashlib.sha256(actual.read_bytes()).hexdigest())
    output.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result))
    if not result['passed']:raise SystemExit(1)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1024)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',required=True,type=Path)
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases)
    else:check(a.directory,a.actual,a.output)
