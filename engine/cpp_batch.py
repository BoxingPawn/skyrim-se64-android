#!/usr/bin/env python3
"""Execute a bounded consecutive group of actual PE C++ startup callbacks."""
import argparse,json,struct,importlib
from pathlib import Path
from capstone import x86
from lift import Function,constant
from unicorn import x86_const as ux
from win_initializers import rip_target
import string_first_cpp as previous
BASE,SIZE=previous.BASE,previous.SIZE
CPP_COUNT=12
OBSERVED_TARGETS=[0x140ceb630,0x140141f00,0x140142480]
# Independently recorded readonly code-pointer candidates, never execution proof.
STATIC_ENTRY_CANDIDATES=[]
BOUNDARY=None
SELECTED=[]
OUTPUT_GLOBALS=set()
VTABLE_LEAVES=set()
instruction_budget=previous.instruction_budget
support_files=previous.support_files
STOP_DESCRIPTION='explicit SE_TARGET at next original C++ callback after selected consecutive group'
FRONTIER_DESCRIPTION='bounded callback group only; remaining original initialization/WinMain/game boot open'
def extend(im,functions):
    global BOUNDARY,SELECTED,OUTPUT_GLOBALS,VTABLE_LEAVES
    roots=previous.extend(im,functions)
    first,last=rip_target(im,0x14153c758),rip_target(im,0x14153c751)
    table=[v for v in struct.unpack('<'+'Q'*((last-first)//8),im.read(first,last-first))if v]
    if not 4<CPP_COUNT<=len(table):raise ValueError('bounded callback count')
    SELECTED=table[:CPP_COUNT]
    if CPP_COUNT==len(table):
        # Stop after the REAL _initterm call has returned, before the original
        # startup-state store. This does not return from or skip a callback.
        site=im.decode(0x14153c75f)
        if site.mnemonic!='call' or site.operands[0].type!=x86.X86_OP_IMM or site.operands[0].imm!=0x14153dfe6 or site.address+site.size!=0x14153c764:
            raise ValueError('original post-C++ initialization boundary changed')
        BOUNDARY=site.address+site.size
        owner=[f for f in functions if BOUNDARY in f.instructions]
        if len(owner)!=1:raise ValueError('post-initializer boundary must belong to exactly one original function')
        owner[0].prefix_stops.add(BOUNDARY)
    else:BOUNDARY=table[CPP_COUNT]
    if SELECTED[:4]!=previous.Oracle.expected_completed[-4:]or BOUNDARY in SELECTED:raise ValueError('original callback frontier/order changed')
    Oracle.expected_completed=previous.Oracle.expected_completed+SELECTED[4:]
    slots=struct.unpack('<16Q',im.read(rip_target(im,0x140cd0231),128))
    if any(a not in slots for a in (0x140cd04a0,0x140cd04b0)):raise ValueError('original fixed-pool allocator vtable changed')
    # Auxiliary allocator method reached by the actual original group path.
    if any(not im.executable(a)for a in OBSERVED_TARGETS):raise ValueError('observed original target is not executable')
    if len(STATIC_ENTRY_CANDIDATES)>256 or any(not im.executable(a)for a in STATIC_ENTRY_CANDIDATES):raise ValueError('bounded readonly entry candidates must be executable')
    selected_set=set(SELECTED);unwind_ends={a:b for a,b,_ in im.unwind_ranges()}
    seen={f.address for f in functions};todo=list(SELECTED[4:])+[0x140cd04a0,0x140cd04b0]+list(OBSERVED_TARGETS)+list(STATIC_ENTRY_CANDIDATES);OUTPUT_GLOBALS=set();VTABLE_LEAVES=set()
    while todo:
        a=todo.pop()
        if a in seen:continue
        # The original table has11130 callbacks, before shared helper bodies.
        # Keep a finite closure limit while allowing that actual startup table.
        if len(seen)>=16384:raise ValueError('bounded C++ group closure budget')
        # Original aggregate constructor and later shared helper exceed512.
        # Helper0x1412cd990:1901 instructions/8745 bytes, bounded static probe.
        # Keep its larger CFG budget local; retain explicit terminal/code guards.
        large=a in(0x1401a7b60,0x1412cd990,0x14153c400,0x14043c320)
        # Size callback/platform-helper budgets from recorded PE ranges, with finite caps.
        # This is a resource bound, not a function/coverage claim or permission
        # to accept an unsupported instruction. The same finite caps apply to helpers.
        recorded_span=max(0,unwind_ends.get(a,a)-a)
        instruction_limit=max(2048 if large else 512,min(8192,recorded_span))
        span_limit=max(16384 if large else 4096,min(65536,recorded_span))
        try:f=Function(im,a,None,max_instructions=instruction_limit,max_span=span_limit,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True)
        except ValueError as error:raise ValueError(f'original C++ group target {a:#x}: {error}')from error
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
        # Actual writable static addresses passed to original constructors.
        # Pointer-sized outputs are compared; any larger indirect object write
        # still stops explicitly until its original layout has been captured.
        for ins in f.instructions.values():
            if ins.mnemonic!='lea' or len(ins.operands)!=2:continue
            op=ins.operands[1]
            if op.type!=x86.X86_OP_MEM or op.mem.base!=x86.X86_REG_RIP:continue
            target=ins.address+ins.size+op.mem.disp
            # MSVC array construction passes its actual constructor callback
            # in R9. Lift those code targets as well as direct call closures.
            if ins.operands[0].type==x86.X86_OP_REG and ins.operands[0].reg==x86.X86_REG_R9 and im.executable(target):todo.append(target)
            for section in im.pe.sections:
                lo=im.base+section.VirtualAddress;hi=lo+max(section.Misc_VirtualSize,section.SizeOfRawData)
                if not lo<=target<hi:continue
                if section.Characteristics&0x80000000:OUTPUT_GLOBALS.add(target&~7)
                elif not section.Characteristics&0x20000000:
                    # Referenced readonly pointer arrays supply candidate entry
                    # points, never execution coverage. Queue only complete
                    # small supported leaves; complex methods remain on demand.
                    length=min(128,((hi-target)//8)*8);entries=[]
                    if length:
                        for candidate in struct.unpack('<'+'Q'*(length//8),im.read(target,length)):
                            if not im.executable(candidate):break
                            entries.append(candidate)
                    if len(entries)>=2:
                        for candidate in entries:
                            if candidate in seen or candidate in VTABLE_LEAVES:continue
                            try:Function(im,candidate,max_instructions=32,max_span=256)
                            except ValueError:continue
                            VTABLE_LEAVES.add(candidate);todo.append(candidate)
                break
    if 0x140008730 in SELECTED:
        # Original callback84 constructs a12-byte pointer/count pair and a
        # separate4-byte counter. Verify their actual writes before extending
        # the serialized static object ranges beyond pointer-size LEAs.
        for lea,ctor,layout in ((0x14000873d,0x140cc85e0,((0,8),(8,4))),
                                (0x14000874a,0x140cc82a0,((0,4),))):
            f=next(f for f in functions if f.address==ctor)
            writes=[]
            for ins in f.instructions.values():
                if ins.mnemonic!='mov' or ins.operands[0].type!=x86.X86_OP_MEM:continue
                op=ins.operands[0]
                if op.mem.base!=x86.X86_REG_RCX or op.mem.index:raise ValueError('static constructor base changed')
                writes.append((op.mem.disp,op.size))
            if tuple(sorted(writes))!=layout:raise ValueError('static constructor field layout changed')
            start=rip_target(im,lea);end=start+max(offset+size for offset,size in layout)
            OUTPUT_GLOBALS.update(range(start&~7,(end+7)&~7,8))
    return roots
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
finalize_driver=previous.finalize_driver
class Oracle(previous.Oracle):
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions);self.extra_globals.update(OUTPUT_GLOBALS)
        self.tolower_imports={int(b['thunk'],16)for b in bindings if b['name']=='tolower'}
        self.stricmp_imports={int(b['thunk'],16)for b in bindings if b['name']=='_stricmp'}
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_crt_import(c,&crt,SE_CRT_TOLOWER);'for a in self.tolower_imports]+[f'case {constant(a)}:return se_crt_import(c,&crt,SE_CRT_STRICMP);'for a in self.stricmp_imports]
    def hook(self,address):
        if address in self.stricmp_imports:
            left=self.uc.reg_read(ux.UC_X86_REG_RCX);right=self.uc.reg_read(ux.UC_X86_REG_RDX)
            if not left or not right:raise AssertionError('original null comparison requires invalid-parameter delivery')
            table=bytes(range(256)).translate(bytes.maketrans(b'ABCDEFGHIJKLMNOPQRSTUVWXYZ',b'abcdefghijklmnopqrstuvwxyz'))
            for i in range(1000000):
                for a in (left+i,right+i):
                    if previous.previous.VM<=a<previous.previous.VM+previous.previous.VM_SIZE:self.check_vm(a,1)
                x=table[self.read(left+i,1)];y=table[self.read(right+i,1)]
                if x!=y or not x:break
            else:raise AssertionError('unterminated original comparison string')
            self.service_hits.add('_stricmp');self.ret((x-y)&0xffffffff);return True
        if address in self.tolower_imports:
            value=self.uc.reg_read(ux.UC_X86_REG_RCX)&0xffffffff
            signed=value if value<0x80000000 else value-0x100000000
            if signed < -1 or signed > 255:raise AssertionError('original tolower outside valid C-locale input')
            # Independent table fixture, not the native branch expression.
            table=bytes(range(256)).translate(bytes.maketrans(b'ABCDEFGHIJKLMNOPQRSTUVWXYZ',b'abcdefghijklmnopqrstuvwxyz'))
            result=0xffffffff if signed==-1 else table[signed]
            self.service_hits.add('tolower');self.ret(result);return True
        return super().hook(address)
if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=8);a.add_argument('--callbacks',type=int,default=12);a.add_argument('--targets',type=Path)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        active=importlib.import_module('cpp_batch');active.CPP_COUNT=a.callbacks
        if a.targets:active.OBSERVED_TARGETS=[int(v,0)for v in json.loads(a.targets.read_text())['targets']]
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='cpp_batch',entry_only=True)
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(original_cpp_callbacks_selected=a.callbacks,original_cpp_callback_addresses=list(map(hex,active.SELECTED)));file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
