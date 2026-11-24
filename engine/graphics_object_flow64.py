#!/usr/bin/env python3
"""Bounded, provenance-based static COM object-flow census for the accepted PE.

Extends graphics_census64 without treating a vtable slot or a member offset as
an interface type. Locations include complete rooted pointer expressions, not
offset-only class guesses. Cross-function stores are conditional type-origin
candidates, not a proof of lifetime, successful HRESULT or runtime reachability.
No original bytes, disassembly or pseudocode are written to the output.
"""
from __future__ import annotations
import argparse
import bisect
import collections
import hashlib
import json
import re
import struct
from pathlib import Path
import capstone
from capstone.x86_const import X86_OP_IMM
import graphics_census64 as g
from pe64 import Image


def rooted(v):
    """A complete persistent expression; never a generic this+offset guess."""
    if not v: return False
    if v[0] == 'const': return v[1] != 0
    if v[0] in ('offset', 'load', 'indexed'): return rooted(v[1])
    return False


def parameter_location(v, function):
    if not v: return False
    if v[0] == 'input': return v[1] == function and (v[2] in g.ARG_REGS or re.fullmatch(r'arg(?:[4-9]|1[0-5])',v[2]) is not None)
    if v[0] in ('offset', 'load', 'indexed'): return parameter_location(v[1], function)
    return False


def substitute(v, function, args):
    if v is None: return None
    if v[0] == 'input' and v[1] == function: return args.get(v[2])
    if v[0] == 'offset': return g.add(substitute(v[1], function, args), v[2])
    if v[0] == 'load':
        base = substitute(v[1], function, args)
        return ('load', base, v[2]) if base is not None else None
    if v[0] == 'indexed':
        base = substitute(v[1],function,args)
        index = substitute(v[2],function,args)
        return ('indexed',base,index,v[3]) if base is not None else None
    return v


def expression(v):
    if v is None: return None
    if v[0] == 'const': return hex(v[1])
    if v[0] == 'input': return f'arg({hex(v[1])},{v[2]})'
    if v[0] == 'interface': return v[1]
    if v[0] == 'offset': return f'({expression(v[1])}{v[2]:+#x})'
    if v[0] == 'load': return f'load{v[2]*8}({expression(v[1])})'
    if v[0] == 'indexed': return f'({expression(v[1])}+index*{v[3]})'
    if v[0] == 'class-object': return f'object-vtable({hex(v[1])})'
    if v[0] == 'allocation-object': return f'allocation({hex(v[1])})'
    if v[0] == 'nullable-object': return f'nullable({expression(v[1])})'
    return repr(v)


def constants(v):
    if not v: return set()
    if v[0] == 'const': return {v[1]}
    if v[0] in ('offset', 'load', 'indexed'): return constants(v[1])
    return set()


def stack_address(v):
    if not v: return False
    if v[0] in ('stack','dynamic-stack','aligned-stack'): return True
    if v[0] == 'unknown' and v[3] == 'rsp': return True
    if v[0] == 'offset': return stack_address(v[1])
    return False


def location_key(v):
    """Array-element origin candidates keep the full base, stride and field.

    An unknown index is existential, not an all-elements initialization proof.
    Constants are deliberately not folded into array ranges with guessed bounds.
    """
    if v is None: return None
    if v[0] == 'indexed': return ('indexed',location_key(v[1]),('any-index',),v[3])
    if v[0] == 'offset': return g.add(location_key(v[1]),v[2])
    if v[0] == 'load': return ('load',location_key(v[1]),v[2])
    return v


OBJECT_KINDS=('class-object','allocation-object','nullable-object')
def nullable_join(a,b):
    if a==b:return a
    if a and b:
        if a[0]=='nullable-object' and b==a[1]:return a
        if b[0]=='nullable-object' and a==b[1]:return b
        if a==g.const(0) and b[0] in OBJECT_KINDS:return b if b[0]=='nullable-object' else ('nullable-object',b)
        if b==g.const(0) and a[0] in OBJECT_KINDS:return a if a[0]=='nullable-object' else ('nullable-object',a)
    return None


def unwind_groups(image):
    """Validate CHAININFO parents and group noncontiguous function portions.

    No gap between portions is decoded. Only original direct CFG edges make
    instructions reachable; a chained table/padding interval is not an entry.
    """
    entries={lo:(hi,info) for lo,hi,info in image.unwind_ranges()}
    parents={};invalid=set()
    for lo,(hi,info) in entries.items():
        try:
            header=image.read(info,4);version=header[0]&7;flags=header[0]>>3
            if not flags&4: continue
            if version not in (1,2) or flags&3:
                invalid.add(lo);continue
            at=info+4+2*((header[2]+1)&~1)
            begin,end,unwind=struct.unpack('<III',image.read(at,12))
            parent=image.base+begin
            if entries.get(parent)!=(image.base+end,image.base+unwind):
                invalid.add(lo);continue
            parents[lo]=parent
        except (ValueError,struct.error,IndexError): invalid.add(lo)
    owners={}
    for lo in entries:
        root=lo;seen=set()
        while root in parents:
            if root in seen or len(seen)>=128:
                invalid.update(seen);root=lo;break
            seen.add(root);root=parents[root]
        owners[lo]=root
    groups=collections.defaultdict(list)
    for lo,(hi,info) in entries.items():groups[owners[lo]].append((lo,hi))
    return owners,{root:sorted(parts) for root,parts in groups.items()},invalid


class FlowState(g.State):
    def __init__(self, regs=None):
        super().__init__(regs)
        self.invalidated = set()
        self.condition = None

    def copy(self):
        x = FlowState(); x.regs = dict(self.regs); x.mem = dict(self.mem)
        x.bytes = dict(self.bytes); x.invalidated = set(self.invalidated)
        x.condition = self.condition
        return x

    def merge(self, other):
        nullable_regs={key:nullable_join(value,other.regs[key]) for key,value in self.regs.items() if key in other.regs}
        nullable_mem={key:nullable_join(value,other.mem[key]) for key,value in self.mem.items() if key in other.mem}
        before = len(self.invalidated)
        self.invalidated.update(other.invalidated)
        old_regs=dict(self.regs);old_mem=dict(self.mem);old_bytes=dict(self.bytes);old_condition=self.condition
        super().merge(other)
        self.regs.update({k:v for k,v in nullable_regs.items() if v is not None})
        self.mem.update({k:v for k,v in nullable_mem.items() if v is not None})
        if self.condition!=other.condition:self.condition=None
        return old_regs!=self.regs or old_mem!=self.mem or old_bytes!=self.bytes or old_condition!=self.condition or before!=len(self.invalidated)


class FlowAnalyzer(g.Analyzer):
    def __init__(self, image, methods, iids=None, arities=None):
        super().__init__(image, methods, iids, arities)
        self.locations = collections.defaultdict(lambda: collections.defaultdict(set))
        self.effects = collections.defaultdict(lambda: collections.defaultdict(set))
        self.returns = {}
        self.contexts = collections.defaultdict(set)
        self.collect = True
        self.current_function = self.current_pc = 0
        self.collect_loads = set()
        self.call_origins = collections.defaultdict(set)
        self.analysis_budget_stops = set()
        self.summary_calls = set()
        self.seed_conflicts = {}
        self.graphics_roots = set(g.RECEIVERS)
        self.fragment_owners = {}
        self.function_parts = {}
        self.class_fields = collections.defaultdict(lambda:collections.defaultdict(lambda:collections.defaultdict(set)))
        self.vtables = {}
        self.vtable_evidence = {}
        self.vtable_cache = {}
        self.origin_calls = {}
        self.constructor_requests = set()
        self.vptr_effects = collections.defaultdict(lambda:collections.defaultdict(set))
        self.allocation_fields=collections.defaultdict(lambda:collections.defaultdict(lambda:collections.defaultdict(set)))
        self.object_locations=collections.defaultdict(set)

    def allocation_site(self, value):
        if value and value[0]=='allocation-object':return value[1]
        if value and value[0]=='unknown' and value[3]=='rax' and value[2] in self.origin_calls:return value[2]
        return None

    def graphics_rooted(self, value):
        return rooted(value) and bool(constants(value)&self.graphics_roots)

    def vtable_methods(self, address):
        if address in self.vtable_cache:return self.vtable_cache[address]
        result=()
        if address is not None and address%8==0 and any(lo<=address and address+8<=hi for lo,hi in self.ro):
            methods=[]
            for index in range(32):
                if not any(lo<=address+index*8 and address+(index+1)*8<=hi for lo,hi in self.ro):break
                target=int.from_bytes(self.image.read(address+index*8,8),'little')
                if not self.image.executable(target):break
                methods.append(target)
            locator_valid=False
            if methods and any(lo<=address-8 and address<=hi for lo,hi in self.ro):
                locator=int.from_bytes(self.image.read(address-8,8),'little')
                if any(lo<=locator and locator+24<=hi for lo,hi in self.ro):
                    signature,offset,cd_offset,type_rva,hierarchy_rva,self_rva=struct.unpack('<6I',self.image.read(locator,24))
                    locator_valid=signature==1 and self.image.base+self_rva==locator
            if locator_valid or len(methods)>=2:
                result=tuple(methods)
                self.vtable_evidence[address]='explicit object-vptr store + validated COL signature/self-RVA' if locator_valid else 'explicit object-vptr store + at least two executable entries (structural candidate)'
        self.vtable_cache[address]=result
        return result

    def instance_class(self, base, state):
        if base and base[0]=='class-object':return base[1]
        vtable=g.number(state.mem.get((base,8)))
        if self.vtable_methods(vtable):return vtable
        return None

    def address(self, ins, op, state):
        m = op.mem
        if m.index and not m.segment:
            index = state.regs.get(g.canonical(ins.reg_name(m.index)))
            if g.number(index) is None:
                base = g.const(ins.address+ins.size) if ins.reg_name(m.base) == 'rip' else state.regs.get(g.canonical(ins.reg_name(m.base))) if m.base else g.const(0)
                if base is not None: return g.add(('indexed',base,index,m.scale),m.disp)
        return super().address(ins,op,state)

    def load(self, addr, size, state):
        # A local unknown write is a tombstone, not permission to reload an
        # older whole-image type-origin candidate for the same location.
        if (addr, size) in state.mem: return state.mem[(addr, size)]
        object_types=self.object_locations.get(location_key(addr),())
        if size==8 and len(object_types)==1 and not any(g.add(location_key(addr),i) in getattr(state,'invalidated',()) for i in range(8)):
            return next(iter(object_types))
        if size==8 and addr and addr[0]=='class-object':return g.const(addr[1])
        if size==8 and addr and addr[0]=='offset':
            base,offset=addr[1:];vtable=self.instance_class(base,state)
            families=self.class_fields.get(vtable,{}).get(offset,{})
            if not families:
                site=self.allocation_site(base);families=self.allocation_fields.get(site,{}).get(offset,{})
            if len(families)==1 and not any(g.add(location_key(addr),i) in getattr(state,'invalidated',()) for i in range(8)):
                return ('interface',next(iter(families)))
        key = location_key(addr)
        if size == 8 and g.number(addr) in self.seed_conflicts: return ('load',addr,size)
        if size == 8 and (key in self.locations or g.number(addr) in g.RECEIVERS):
            if any(g.add(key,i) in getattr(state,'invalidated',()) for i in range(size)): return None
        if size == 8 and key in self.locations and g.number(addr) not in g.RECEIVERS:
            families = self.locations[key]
            if len(families) == 1:
                family = next(iter(families))
                if self.collect: self.collect_loads.add((self.current_function, self.current_pc, addr, family))
                return ('interface', family)
        # A Win64 incoming fifth argument is [entry_rsp+0x28], not the
        # pre-CALL outgoing [rsp+0x20]. Retain its pointer identity so creator
        # wrappers with output parameters beyond R9 have substitutable effects.
        if size == 8 and addr and addr[0] == 'stack' and 0x28 <= addr[1] < 0x28+12*8 and addr[1]%8 == 0:
            name = 'arg'+str(4+(addr[1]-0x28)//8)
            return state.regs.get(name,('input',self.current_function,name))
        return super().load(addr, size, state)

    def store(self, addr, size, val, state):
        super().store(addr, size, val, state)
        if addr is not None and hasattr(state,'invalidated'):
            state.invalidated.update(g.add(location_key(addr),i) for i in range(size))
        if addr is not None and val is None: state.mem[(addr, size)] = None
        if self.collect and size==8 and val and val[0] in OBJECT_KINDS and rooted(addr):self.object_locations[location_key(addr)].add(val)
        if self.collect and size==8 and val and val[0]=='const' and parameter_location(addr,self.current_function):
            if self.vtable_methods(g.number(val)):self.vptr_effects[self.current_function][addr].add(g.number(val))
        if self.collect and size == 8 and val and val[0] == 'interface':
            family = val[1]
            origin = (self.current_function, self.current_pc)
            if rooted(addr):
                self.locations[location_key(addr)][family].add(origin)
                self.graphics_roots.update(constants(addr))
            elif parameter_location(addr, self.current_function):
                self.effects[self.current_function][addr].add(family)
            if addr and addr[0]=='offset' and 0<addr[2]<=0x10000 and addr[2]%8==0:
                vtable=self.instance_class(addr[1],state)
                if vtable is not None:
                    self.class_fields[vtable][addr[2]][family].add(origin)
                    self.vtables[vtable]=self.vtable_methods(vtable)
                elif addr[1] and addr[1][0]=='unknown' and addr[1][3]=='rax':
                    target=self.origin_calls.get(addr[1][2])
                    if target in self.ranges:self.constructor_requests.add(target)
                site=self.allocation_site(addr[1])
                if site is not None:self.allocation_fields[site][addr[2]][family].add(origin)

    def record(self, ins, family, slot, function, state):
        if not self.collect: return
        super().record(ins, family, slot, function, state)
        self.call_origins[(ins.address, family, slot)].add(self.phase)

    def call(self, ins, target, function, state):
        address = g.number(target)
        if self.collect and address in self.ranges:self.origin_calls[ins.address]=address
        args = {r:state.regs[r] for r in g.ARG_REGS if r in state.regs}
        for index in range(4,16):
            value = self.arg(index,state)
            if value is not None: args['arg'+str(index)] = value
        # Contexts are distinct, never a last-writer-wins union of arguments
        # from incompatible callers. Generic parameter expressions are not
        # used as type seeds in an unrelated function.
        if self.collect and address in self.ranges:
            meaningful = {r:v for r,v in args.items() if v and (v[0] in ('interface',*OBJECT_KINDS) or rooted(v))}
            if meaningful and any(v[0] in ('interface',*OBJECT_KINDS) or self.graphics_rooted(v) for v in meaningful.values()):
                variants = self.contexts[address]
                variants.add(tuple(sorted(meaningful.items())))
                if len(variants)>8:
                    variants.remove(max(variants,key=repr))
        extra = None
        if target and target[0] == 'method' and target[1] == 'ID3D11Device' and args.get('rcx') == ('interface','ID3D11Device'):
            name = self.methods[target[1]][target[2]]
            created = {'CreateVertexShader':'ID3D11VertexShader','CreatePixelShader':'ID3D11PixelShader',
                       'CreateGeometryShader':'ID3D11GeometryShader','CreateGeometryShaderWithStreamOutput':'ID3D11GeometryShader',
                       'CreateHullShader':'ID3D11HullShader','CreateDomainShader':'ID3D11DomainShader','CreateComputeShader':'ID3D11ComputeShader',
                       'CreateInputLayout':'ID3D11InputLayout','CreateBlendState':'ID3D11BlendState','CreateDepthStencilState':'ID3D11DepthStencilState',
                       'CreateRasterizerState':'ID3D11RasterizerState','CreateSamplerState':'ID3D11SamplerState',
                       'CreateQuery':'ID3D11Query','CreatePredicate':'ID3D11Predicate','CreateDeferredContext':'ID3D11DeviceContext',
                       'CreateCounter':'ID3D11Counter','CreateClassLinkage':'ID3D11ClassLinkage'}
            count = self.arities.get((target[1],target[2]))
            if name in created and count: extra = (self.arg(count-1,state),created[name])
        elif target and target[0] == 'method' and args.get('rcx') == ('interface',target[1]):
            family,slot = target[1:]; name = self.methods[family][slot]
            if family == 'IDXGISwapChain' and name == 'GetBuffer':
                iid = g.number(self.arg(2,state))
                if iid is not None and any(lo<=iid and iid+16<=hi for lo,hi in self.ro):
                    result = self.iids.get(self.image.read(iid,16))
                    if result in self.methods: extra = (self.arg(3,state),result)
            elif family.startswith('IDXGI') and name in ('GetParent','GetDevice'):
                iid = g.number(self.arg(1,state))
                if iid is not None and any(lo<=iid and iid+16<=hi for lo,hi in self.ro):
                    result = self.iids.get(self.image.read(iid,16))
                    if result in self.methods: extra = (self.arg(2,state),result)
            elif family.startswith('ID3D11') and name == 'GetDevice': extra = (self.arg(1,state),'ID3D11Device')
            elif family.startswith('ID3D11') and name == 'GetResource': extra = (self.arg(1,state),'ID3D11Resource')
        valid_method = target and target[0] == 'method' and args.get('rcx') == ('interface',target[1])
        opaque = not valid_method and address not in self.imports
        invalidate_stack = opaque and any(stack_address(v) for v in args.values())
        super().call(ins, target, function, state)
        if invalidate_stack:
            state.mem={k:v for k,v in state.mem.items() if not stack_address(k[0])}
            state.bytes={k:v for k,v in state.bytes.items() if not stack_address(k)}
        if extra: self.store(extra[0],8,('interface',extra[1]),state)
        if address in self.effects:
            for location, families in self.effects[address].items():
                if len(families) != 1: continue
                actual = substitute(location, address, args)
                if actual is None: continue
                self.store(actual, 8, ('interface', next(iter(families))), state)
                if self.collect: self.summary_calls.add((ins.address, address))
        if address in self.vptr_effects:
            for location,vtables in self.vptr_effects[address].items():
                if len(vtables)==1:self.store(substitute(location,address,args),8,g.const(next(iter(vtables))),state)
        if address in self.returns: state.regs['rax'] = self.returns[address]

    def step(self, ins, function, state):
        self.current_pc, self.current_function = ins.address, function
        # Unknown VALUE is distinct from nonexistent ADDRESS identity. After
        # a join/dynamic stack change, retain a fresh untyped symbol for the
        # current register value. This lets an explicit store [rsp+20h]
        # followed by a load [rsp+20h] alias without guessing RSP's number.
        def unknown_registers():
            for register in ('rax','rcx','rdx','rbx','rsp','rbp','rsi','rdi','r8','r9','r10','r11','r12','r13','r14','r15'):
                state.regs.setdefault(register,('unknown',function,ins.address,register))
        unknown_registers()
        ops=ins.operands;mnemonic=g.mnemonic(ins)
        old_condition=getattr(state,'condition',None)
        if len(ops)==2 and ops[0].type==g.X86_OP_REG and ins.reg_name(ops[0].reg)=='rsp' and ops[0].size==8:
            before=state.regs.get('rsp');rhs=self.read(ins,ops[1],state)
            if before is not None and mnemonic in ('sub','add') and g.number(rhs) is None:
                # Dynamic alloca size is not guessed. The allocation site and
                # predecessor frame form an opaque symbolic stack origin, so
                # exact outgoing [rsp+0x20] stores still reach fifth arguments.
                self.write(ins,ops[0],('dynamic-stack',function,ins.address,before),state);state.condition=None;return
            mask=g.number(rhs)
            low_bits=(~mask)&((1<<64)-1) if mask is not None else None
            if before is not None and mnemonic=='and' and mask and low_bits&(low_bits+1)==0:
                self.write(ins,ops[0],('aligned-stack',before,mask),state);state.condition=None;return
        super().step(ins, function, state)
        unknown_registers()
        for register,value in list(state.regs.items()):
            site=self.allocation_site(value)
            if site in self.allocation_fields:state.regs[register]=('allocation-object',site)
        try:written={g.canonical(ins.reg_name(r)) for r in ins.regs_access()[1]}
        except capstone.CsError:written=set()
        if written&{'rflags','eflags'} or old_condition in written:state.condition=None
        if mnemonic=='test' and len(ops)==2 and ops[0].type==g.X86_OP_REG and ops[1].type==g.X86_OP_REG and ops[0].reg==ops[1].reg and ops[0].size==8:
            state.condition=g.canonical(ins.reg_name(ops[0].reg))
        elif mnemonic=='cmp' and len(ops)==2 and ops[0].type==g.X86_OP_REG and ops[0].size==8 and self.read(ins,ops[1],state)==g.const(0):
            state.condition=g.canonical(ins.reg_name(ops[0].reg))

    def function(self, lo, hi, initial=None):
        """Solve first, then record at final incoming states (no stale facts)."""
        parts=self.function_parts.get(self.fragment_owners.get(lo,lo),[(lo,hi)])
        total_bytes=sum(end-start for start,end in parts)
        if total_bytes > 128*1024:
            self.analysis_budget_stops.add(lo); return
        insns=[]
        for start,end in parts: insns.extend(self.image.decoder.disasm(self.image.read(start,end-start),start))
        if not insns: return
        if len(insns) > 16000:
            self.analysis_budget_stops.add(lo); return
        if sum(i.size for i in insns) != total_bytes: self.incomplete_functions.add(lo)
        by_pc = {i.address:i for i in insns}
        entry = {r:('input',lo,r) for r in ('rax','rcx','rdx','rbx','rbp','rsi','rdi','r8','r9','r10','r11','r12','r13','r14','r15')}
        entry.update(initial or {})
        incoming = {lo:FlowState(entry)}
        pending = collections.deque([lo]); visits = collections.Counter()
        self.collect = False
        while pending:
            pc = pending.popleft(); ins = by_pc.get(pc)
            if ins is None: continue
            visits[pc] += 1
            if visits[pc] > 24:
                self.analysis_budget_stops.add(lo); self.collect = True; return
            state = incoming[pc].copy(); self.step(ins,lo,state)
            if ins.group(capstone.CS_GRP_RET) or g.mnemonic(ins) in ('int3','ud2'): continue
            successors = []
            if ins.group(capstone.CS_GRP_JUMP):
                if ins.operands and ins.operands[0].type == X86_OP_IMM: successors.append(ins.operands[0].imm)
                if g.mnemonic(ins) != 'jmp': successors.append(pc+ins.size)
            else: successors.append(pc+ins.size)
            for succ in successors:
                if succ not in by_pc: continue
                out=state.copy();condition=out.condition;value=out.regs.get(condition)
                if g.mnemonic(ins) in ('je','jz','jne','jnz') and value and value[0]=='nullable-object':
                    taken=succ==ins.operands[0].imm;zero=taken if g.mnemonic(ins) in ('je','jz') else not taken
                    out.regs[condition]=g.const(0) if zero else value[1]
                if succ not in incoming: incoming[succ] = out; pending.append(succ)
                elif incoming[succ].merge(out): pending.append(succ)
        self.collect = True
        return_values = []
        for pc, state in sorted(incoming.items()):
            ins = by_pc[pc]
            if ins.group(capstone.CS_GRP_RET):
                value=state.regs.get('rax');vtable=self.instance_class(value,state)
                return_values.append(('class-object',vtable) if vtable is not None else value)
            self.step(ins,lo,state.copy())
        if initial is None: self.returns.pop(lo,None)
        if initial is None and return_values:
            v=return_values[0]
            for other in return_values[1:]:v=nullable_join(v,other)
            if v and (v[0] in ('interface',*OBJECT_KINDS) or v[0] in ('load','offset') and self.graphics_rooted(v)): self.returns[lo] = v


def build_index(image, ranges, owners=None):
    starts = [lo for lo,hi in ranges]
    refs = collections.defaultdict(set); callers = collections.defaultdict(set)
    edges = collections.defaultdict(dict)
    def owner(pc):
        i = bisect.bisect_right(starts,pc)-1
        fragment=ranges[i][0] if i >= 0 and pc < ranges[i][1] else None
        return (owners or {}).get(fragment,fragment)
    decoder = capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_64)
    decoder.skipdata = True
    for lo,hi in image.code:
        for pc,size,m,ops in decoder.disasm_lite(image.read(lo,hi-lo),lo):
            m = m.split()[-1]
            if m in ('mov','lea','call','jmp') and 'rip ' in ops:
                match = re.search(r'\[rip ([+-]) (0x[0-9a-f]+)\]',ops)
                if match:
                    address = pc+size+int(match[2],16)*(1 if match[1] == '+' else -1)
                    refs[address].add((pc,owner(pc)))
            if m in ('call','jmp') and re.fullmatch(r'0x[0-9a-f]+',ops):
                target = int(ops,16)
                if image.executable(target):
                    function = owner(pc)
                    callers[target].add(function)
                    if function is not None: edges[function].setdefault(target,pc)
    return refs,callers,edges


def direct_closure(roots, edges, bounds, limit=6):
    """Direct CALL/tail-JMP candidate graph only, no indirect edge guesses."""
    found = {r:{'depth':0,'root':hex(r)} for r in roots}
    queue = collections.deque(roots)
    while queue:
        function = queue.popleft(); depth = found[function]['depth']
        if depth >= limit: continue
        for target,site in edges.get(function,{}).items():
            if target in bounds and target not in found:
                found[target] = {'depth':depth+1,'parent':hex(function),'site':hex(site)}
                queue.append(target)
    return found


def profile(family, slot, methods, profiles):
    if family in ('IDXGIDevice','ID3D11InfoQueue'):
        return {'status':'stop','profile':'Interface is not exposed; its producing QueryInterface is outside the guest profile'}
    explicit = profiles.get((family,slot))
    if explicit: return explicit
    name = methods[family][slot]
    if name in ('AddRef','Release'):
        return {'status':'implemented','profile':'Live typed proxy; guest/native ownership and pins'}
    textures = ('ID3D11Texture1D','ID3D11Texture2D','ID3D11Texture3D')
    shaders = ('ID3D11VertexShader','ID3D11PixelShader','ID3D11ComputeShader',
               'ID3D11GeometryShader','ID3D11HullShader','ID3D11DomainShader','ID3D11InputLayout')
    views = ('ID3D11ShaderResourceView','ID3D11RenderTargetView','ID3D11DepthStencilView','ID3D11UnorderedAccessView','ID3D11View')
    if family in textures:
        if name == 'QueryInterface': return {'status':'partial','profile':'IUnknown/DeviceChild/Resource/Texture1D/2D/3D; native HRESULT/NULL on dimension mismatch; other IIDs stop'}
        if name in ('GetDevice','GetType','GetDesc'): return {'status':'implemented','profile':'Live texture proxy; exact Win64 output width, native query and owned device reference'}
        return {'status':'stop','profile':'Texture private-data and eviction methods remain unsupported'}
    if family in shaders:
        if name == 'QueryInterface': return {'status':'partial','profile':'IUnknown/DeviceChild and the matching specific interface IID; other IIDs stop'}
        if name == 'GetDevice': return {'status':'implemented','profile':'Same native device with one owned guest reference'}
        return {'status':'stop','profile':'Other device-child methods are not exposed'}
    if family in views:
        if name == 'GetResource': return {'status':'implemented','profile':'Admitted parent resource, native AddRef and same typed guest identity'}
        if name in ('QueryInterface','GetDevice','GetDesc'):
            if family in ('ID3D11RenderTargetView','ID3D11DepthStencilView'):
                return {'status':'stop','profile':'RTV/DSV direct QueryInterface/GetDevice/GetDesc are not exposed'}
            return {'status':'partial','profile':'SRV Texture1D/3D and UAV Buffer/Texture3D parents only; Texture2D view getters stop'}
        return {'status':'stop','profile':'Private-data methods remain unsupported'}
    if family in ('ID3D11Buffer','ID3D11Query','ID3D11Predicate','ID3D11SamplerState',
                   'ID3D11BlendState','ID3D11DepthStencilState','ID3D11RasterizerState'):
        return {'status':'stop','profile':'Direct object method has no guest route; context methods/native probes do not implement it'}
    if family == 'ID3D11Resource':
        if name in ('QueryInterface','GetDevice','GetType'):
            return {'status':'partial','profile':'Texture1D/2D/3D parents only; Buffer resource methods stop'}
        return {'status':'stop','profile':'Private-data/eviction methods remain unsupported'}
    return {'status':'object-profile-review','profile':'Consult resource/view/shader table; not implied implemented by a context route'}


def bridge_thunk(family,slot):
    fixed={'ID3D11Device':(0x7005000000,0),'ID3D11DeviceContext':(0x7005000000,1),
           'IDXGISwapChain':(0x7005000000,8),'IDXGIFactory':(0x7006000000,0),
           'IDXGIAdapter':(0x7006000000,2),'IDXGIOutput':(0x7006000000,3)}
    if family in ('IDXGIDevice','ID3D11InfoQueue'): return 'interface not exposed'
    if family not in fixed: return 'allocation-dependent: bank + object-index*4096 + slot*16; see guest_slots.h'
    base,index=fixed[family];return hex(base+index*4096+slot*16)


def run(image, native, inventory, closure=None, rounds=6):
    if image.sha256 != g.IMAGE_SHA: raise ValueError('exact accepted GOG executable required')
    if not 1<=rounds<=16:raise ValueError('rounds must be in 1..16')
    arities = {}; methods = g.sdk_methods(native,arities)
    profiles = g.inventory_profiles(inventory,methods)
    a = FlowAnalyzer(image,methods,g.sdk_iids(native),arities)
    owners,groups,invalid_chains=unwind_groups(image)
    a.fragment_owners,a.function_parts=owners,groups
    ranges = sorted(set((lo,hi) for lo,hi,u in image.unwind_ranges()))
    bounds = dict(ranges); starts = [lo for lo,hi in ranges]
    candidates, roots, thunks, sweep = g.candidates(image)
    a.imports.update(thunks)
    refs,callers,edges = build_index(image,ranges,owners)
    reference_addresses = sorted(refs)
    selected = set()
    for root in roots:
        i = bisect.bisect_right(starts,root)-1
        if i >= 0 and root < ranges[i][1]: selected.add(owners[ranges[i][0]])
    metrics = []
    def flow_signature():
        return (frozenset((location,frozenset(families)) for location,families in a.locations.items()),
                frozenset((function,location,frozenset(families)) for function,locations in a.effects.items() for location,families in locations.items()),
                frozenset(a.returns.items()),frozenset((function,context) for function,contexts in a.contexts.items() for context in contexts),
                frozenset(selected),frozenset(a.seed_conflicts),
                frozenset((vtable,offset,frozenset(families)) for vtable,fields in a.class_fields.items() for offset,families in fields.items()),
                frozenset(a.constructor_requests),frozenset(a.origin_calls.items()),frozenset((function,location,frozenset(vtables)) for function,locations in a.vptr_effects.items() for location,vtables in locations.items()),
                frozenset((site,offset,frozenset(families)) for site,fields in a.allocation_fields.items() for offset,families in fields.items()),
                frozenset((location,frozenset(types)) for location,types in a.object_locations.items()))
    for round_ in range(rounds):
        before = flow_signature()
        # New persistent locations select functions that read their complete
        # global-root expression, not all members at the same byte offset.
        # Nearby references ONLY expand the functions selected for analysis:
        # e.g. LEA of a containing structure followed by an exact field load.
        # They never seed a nearby cell or infer a type from a field offset.
        for address in a.graphics_roots:
            low = bisect.bisect_left(reference_addresses,address-256)
            high = bisect.bisect_right(reference_addresses,address+256)
            for ref in reference_addresses[low:high]:
                selected.update(f for pc,f in refs[ref] if f in bounds)
        for function in set(a.effects)|set(a.returns): selected.update(f for f in callers[function] if f in bounds)
        selected.update(a.constructor_requests)
        for vtable,methods_ in sorted(a.vtables.items()):
            for target in methods_:
                if target in bounds:
                    variants=a.contexts[target];variants.add((('rcx',('class-object',vtable)),))
                    if len(variants)>8:variants.remove(max(variants,key=repr))
        a.calls.clear(); a.descriptors.clear(); a.call_origins.clear()
        for lo in sorted(selected): a.function(lo,bounds[lo])
        contexts = [(f,ctx) for f,variants in a.contexts.items() for ctx in sorted(variants,key=repr)[:8] if f in bounds]
        for lo,ctx in sorted(contexts,key=repr): a.function(lo,bounds[lo],dict(ctx))
        selected.update(lo for lo,ctx in contexts)
        # Root windows cover leaf/chained-code gaps. Marked separately from
        # final-state CFG observations and never used for descriptors.
        for root in sorted(roots):
            i = bisect.bisect_right(starts,root)-1
            owner = owners[ranges[i][0]] if i >= 0 and root < ranges[i][1] else root
            a.root_window(root,owner)
        after = (len(a.locations),len(a.effects),len(a.returns),len(selected))
        for address,family in g.RECEIVERS.items():
            alternatives = set(a.locations.get(g.const(address),{}))-{family}
            if alternatives: a.seed_conflicts[address] = alternatives
        metrics.append({'round':round_+1,'persistent_locations':after[0],'parameter_effect_summaries':after[1],
                        'typed_return_summaries':after[2],'selected_functions':after[3],
                        'typed_calls':len(a.calls),'contexts':len(contexts),'wrapper_vtables':len(a.class_fields),'allocation_wrappers':len(a.allocation_fields),'constructor_requests':len(a.constructor_requests)})
        print(json.dumps(metrics[-1],sort_keys=True),flush=True)
        if before == flow_signature() and round_ >= 1: break
    converged=before==flow_signature()
    reachable = {}; closure_roots = [0x140943d00,0x1409446e0]
    if closure:
        c = json.loads(closure.read_text())
        if c.get('image_sha256')!=image.sha256:raise ValueError('closure snapshot belongs to another executable')
        closure_roots = [int(r,16) for r in c['roots']]
    reachable = direct_closure(closure_roots,edges,bounds)
    typed = sorted(a.calls.values(),key=lambda x:(int(x['callsite'],16),x['interface'],x['slot']))
    for item in typed:
        family,slot = item['interface'],item['slot']
        item['bridge'] = profile(family,slot,methods,profiles)
        item['bridge_thunk'] = bridge_thunk(family,slot)
        item['analysis_evidence'] = sorted(a.call_origins[(int(item['callsite'],16),family,slot)])
        item['attribution_kind'] = 'provenance-supported possible receiver type; not a must-alias or runtime claim'
        item['newgame_direct_closure'] = reachable.get(int(item['function'],16))
        item['call_admission_verified'] = False
        request=item.get('query_interface_requested')
        allowed={'ID3D11Device':{'IUnknown','ID3D11Device','ID3D11DeviceContext','IDXGIDevice1'},
                 'ID3D11DeviceContext':{'IUnknown','ID3D11Device','ID3D11DeviceContext'},
                 'IDXGIFactory':{'IUnknown','IDXGIFactory'}}
        if request and family in allowed and request not in allowed[family]:
            item['known_profile_rejection']='Producing QueryInterface IID '+request+' is an explicit stop'
    sites = {x['callsite'] for x in typed}
    method_groups = collections.defaultdict(list)
    for item in typed: method_groups[(item['interface'],item['slot'])].append(item['callsite'])
    locations = [{'location':expression(v),'root_cells':[hex(x) for x in sorted(constants(v))],
                  'ambiguous':len(families)>1,
                  'seed_conflict':g.number(v) in a.seed_conflicts,
                  'types':[{'interface':f,'stores':[{'function':hex(lo),'site':hex(pc)} for lo,pc in sorted(origins)]}
                           for f,origins in sorted(families.items())]}
                 for v,families in sorted(a.locations.items(),key=lambda x:repr(x[0]))]
    return {'schema':1,'input_sha256':image.sha256,'static_only':True,'runtime_or_gameplay_coverage':False,
            'seed_receivers':{hex(k):v for k,v in g.RECEIVERS.items()},
            'seed_conflicts':[{'address':hex(addr),'seed':g.RECEIVERS[addr],
                               'store_origin_types':sorted(types),'action':'disable cross-function seed propagation; local factory output facts remain valid'}
                              for addr,types in sorted(a.seed_conflicts.items())],
            'source_sha256':{p:hashlib.sha256((Path(__file__).parent/p).read_bytes()).hexdigest() for p in
                             ('graphics_object_flow64.py','graphics_census64.py','check_graphics_object_flow64.py',
                              'd3d11/guest_bridge.hpp','d3d11/guest_bridge_api.cpp','d3d11/dxgi_guest_api.cpp',
                              'd3d11/guest_slots.h','d3d11/guest_bridge_inventory.md')},
            'sdk_headers_sha256':{str(path.relative_to(native)):hashlib.sha256(path.read_bytes()).hexdigest()
                                  for path in sorted(list((native/'directx').glob('*.h'))+[native/'windows/unknwn.h'])},
            'newgame_closure_snapshot':None if not closure else {'sha256':hashlib.sha256(closure.read_bytes()).hexdigest(),
                'input_com_observations':len(c['com_vtable_calls_attributed']),
                'input_unique_com_sites':len({x['site'] for x in c['com_vtable_calls_attributed']}),
                'note':'Prior closure roots reused; membership independently rebuilt from unique direct edges in unwind-bounded linear sweep'},
            'newgame_direct_closure':{'roots':[hex(r) for r in closure_roots],'max_depth':6,'functions':len(reachable),
                'limitations':'Unwind-bounded direct targets only; no indirect/callback/leaf-fallback edges; static broad overapproximation, not executed path'},
            'statistics':dict(sweep,unwind_intervals=len(ranges),analyzed_functions=len(selected),
                              typed_call_sites=len(sites),typed_interface_calls=len(typed),
                              unresolved_indirect_candidates=sum(x['callsite'] not in sites for x in candidates),
                              propagated_location_count=len(locations),ambiguous_locations=sum(x['ambiguous'] for x in locations),
                              allocation_wrapper_count=len(a.allocation_fields),object_location_count=len(a.object_locations),wrapper_vtable_count=len(a.class_fields)),
            'rounds':metrics,'fixpoint_converged_within_bounds':converged,'propagated_locations':locations,'typed_calls':typed,
            'unwind_groups':{'function_groups':len(groups),'chained_portions':sum(len(parts)-1 for parts in groups.values()),
                             'invalid_chain_portions':[hex(x) for x in sorted(invalid_chains)],
                             'method':'Complete CHAININFO parent records checked; only original direct branches/fallthroughs traverse noncontiguous portions'},
            'parameter_effects':[{'function':hex(function),'location':expression(location),'interfaces':sorted(types)}
                                 for function,locations in sorted(a.effects.items()) for location,types in sorted(locations.items(),key=lambda x:repr(x[0]))],
            'return_summaries':[{'function':hex(function),'value':expression(value)} for function,value in sorted(a.returns.items())],
            'wrapper_fields':[{'vtable':hex(vtable),'evidence':a.vtable_evidence[vtable],
                'method_entries':[hex(target) for target in a.vtables[vtable]],
                'fields':[{'offset':offset,'ambiguous':len(families)>1,
                           'types':[{'interface':family,'stores':[{'function':hex(lo),'site':hex(pc)} for lo,pc in sorted(origins)]}
                                    for family,origins in sorted(families.items())]} for offset,families in sorted(fields.items())]}
                              for vtable,fields in sorted(a.class_fields.items())],
            'constructor_requests':[hex(target) for target in sorted(a.constructor_requests)],
            'allocation_fields':[{'allocation_call':hex(site),'allocator_target':hex(a.origin_calls[site]),
                'fields':[{'offset':offset,'ambiguous':len(families)>1,'types':[{'interface':family,'stores':[{'function':hex(lo),'site':hex(pc)} for lo,pc in sorted(origins)]} for family,origins in sorted(families.items())]} for offset,families in sorted(fields.items())]}
                                 for site,fields in sorted(a.allocation_fields.items())],
            'object_locations':[{'location':expression(location),'types':[expression(value) for value in sorted(types,key=repr)],'ambiguous':len(types)>1}
                                for location,types in sorted(a.object_locations.items(),key=lambda x:repr(x[0]))],
            'method_census':[{'interface':f,'slot':s,'method':methods[f][s],'bridge':profile(f,s,methods,profiles),'bridge_thunk':bridge_thunk(f,s),'sites':sites}
                             for (f,s),sites in sorted(method_groups.items())],
            'creation_descriptors':sorted(a.descriptors.values(),key=lambda x:(int(x['callsite'],16),x['method'])),
            'unresolved_indirect_candidates':[x for x in candidates if x['callsite'] not in sites],
            'analysis_budget_stops':[hex(x) for x in sorted(a.analysis_budget_stops)],
            'incomplete_function_addresses':[hex(x) for x in sorted(a.incomplete_functions)],
            'limitations':[
                'Type-origin propagation is a static candidate relation, not a must-alias invariant or proof a factory succeeds.',
                'No member-offset-only inference: a location must retain its global-root expression or a substituted function argument.',
                'Conflicting interface origins disable persistent-location propagation; unknown writes in the current function invalidate stale facts.',
                'Interprocedural effects are conditional may-writes; opaque calls, object lifetime, all aliases and all write sites are not solved.',
                'Unknown-index element origins retain the entire array base, scale and field; they are existential candidates, not all-elements type or bounds proofs.',
                'References within 256 bytes of a graphics root only select extra functions to analyze; all interface attribution still requires exact expressions and typed origins.',
                'Dynamic/allocation/merge stack values retain untyped symbolic origins, never guessed numeric stack deltas; opaque calls invalidate addressed stack cells.',
                'Wrapper fields require an explicit original object-vptr store or a vtable-method this-context; vtables are keyed separately, never conflated by member offset alone.',
                'Wrapper candidates use a validated x64 COL or at least two executable entries; vtable scans stop at 32 entries and methods without unwind bounds stay unresolved.',
                'Plain wrapper fields retain their exact original allocator call-site identity and a known COM factory output; equal offsets/sizes at another allocation site are never type proofs.',
                'Nullable wrapper summaries require an original 64-bit TEST/CMP and JZ/JNZ non-null edge before field attribution; narrowed 32-bit tests do not prove a 64-bit pointer non-null.',
                'At most 6 rounds by default, 8 distinct typed argument contexts/function, 24 CFG visits/instruction, 16000 instructions/128KiB/function.',
                'CFG results are recorded after convergence; root windows are separately labeled bounded path candidates.',
                'Validated CHAININFO groups preserve direct CFG across noncontiguous portions; leaf bodies, indirect jump-table successors and return summaries remain incomplete.',
                'Remaining indirect candidates include unrelated engine C++ methods; they must not be labeled missing D3D11 calls.',
                'Implemented bridge method names do not imply all descriptors/formats/arguments are admitted.',
                'No original execution, strict-prefix rerun, shader equivalence, Helgen/gameplay or Android execution claim.']}


def validate_result(result):
    """Cross-check metadata counts and joins; no executable needed."""
    calls=result['typed_calls'];stats=result['statistics']
    keys={(x['callsite'],x['interface'],x['slot']) for x in calls}
    sites={x['callsite'] for x in calls}
    if len(keys)!=len(calls) or len(calls)!=stats['typed_interface_calls'] or len(sites)!=stats['typed_call_sites']:
        raise ValueError('typed call/site counts disagree')
    grouped=collections.defaultdict(set)
    for item in calls:
        if item['vtable_byte_offset']!=8*item['slot'] or item['call_admission_verified'] is not False:
            raise ValueError('invalid ABI offset or execution claim')
        grouped[(item['interface'],item['slot'])].add(item['callsite'])
    summary={(item['interface'],item['slot']):set(item['sites']) for item in result['method_census']}
    if dict(grouped)!=summary:raise ValueError('method/site join disagrees')
    unresolved=result['unresolved_indirect_candidates']
    if len(unresolved)!=stats['unresolved_indirect_candidates'] or sites&{x['callsite'] for x in unresolved}:
        raise ValueError('unresolved partition disagrees')
    groups=result['unwind_groups']
    if groups['function_groups']+groups['chained_portions']!=stats['unwind_intervals']:
        raise ValueError('unwind group counts disagree')
    if result['static_only'] is not True or result['runtime_or_gameplay_coverage'] is not False:
        raise ValueError('static analysis is not runtime coverage')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('image',type=Path); p.add_argument('--native-include',type=Path,required=True)
    p.add_argument('--inventory',type=Path,default=Path(__file__).parent/'d3d11/guest_bridge_inventory.md')
    p.add_argument('--closure',type=Path); p.add_argument('--rounds',type=int,default=6)
    p.add_argument('--out',type=Path,required=True)
    args = p.parse_args()
    result = run(Image(args.image),args.native_include,args.inventory,args.closure,args.rounds)
    validate_result(result)
    args.out.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result['statistics'],sort_keys=True))


if __name__ == '__main__': main()
