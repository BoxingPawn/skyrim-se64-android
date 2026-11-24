#!/usr/bin/env python3
"""Read-only D3D11/DXGI call census, with explicit unresolved indirect calls.

No game bytes, instruction text, shader payloads, or pseudocode are emitted.
A call through slot N is NOT sufficient to identify its COM interface. Only
seeded receiver globals, native graphics-import outputs, and propagated typed
arguments establish a reported interface. Results are static, never coverage.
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
from capstone.x86_const import X86_OP_IMM, X86_OP_MEM, X86_OP_REG
from pe64 import Image

# These receiver cells are anchored by already-observed original VS creation,
# immediate-context calls, and Present. They apply only to this exact GOG PE.
IMAGE_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
RECEIVERS = {0x143287e10: 'ID3D11Device', 0x143289bb0: 'ID3D11DeviceContext',
             0x143289b98: 'IDXGISwapChain'}
VOLATILE = ('rax', 'rcx', 'rdx', 'r8', 'r9', 'r10', 'r11')
ARG_REGS = ('rcx', 'rdx', 'r8', 'r9')
TARGET_INTERFACES = ('ID3D11Device', 'ID3D11DeviceContext', 'IDXGIDevice',
                     'IDXGIDevice1', 'IDXGIFactory', 'IDXGIAdapter', 'IDXGIOutput',
                     'IDXGISwapChain')

def canonical(name):
    aliases = {'eax':'rax','ax':'rax','al':'rax','ah':'rax',
               'ebx':'rbx','bx':'rbx','bl':'rbx','bh':'rbx',
               'ecx':'rcx','cx':'rcx','cl':'rcx','ch':'rcx',
               'edx':'rdx','dx':'rdx','dl':'rdx','dh':'rdx',
               'esi':'rsi','si':'rsi','sil':'rsi','edi':'rdi','di':'rdi','dil':'rdi',
               'ebp':'rbp','bp':'rbp','bpl':'rbp','esp':'rsp','sp':'rsp','spl':'rsp'}
    return aliases.get(name, re.sub(r'^(r\d+)[dwb]$', r'\1', name))

def const(n): return ('const', n & ((1 << 64) - 1))
def number(v): return v[1] if v and v[0] == 'const' else None

def add(v, n):
    if v is None: return None
    if v[0] == 'const': return const(v[1] + n)
    if v[0] == 'stack': return ('stack', v[1] + n)
    if v[0] == 'offset': return ('offset', v[1], v[2] + n)
    return v if not n else ('offset', v, n)


def sdk_methods(native, arities=None):
    """The SDK C vtables include inherited methods in the actual ABI order."""
    result = {}
    for p in (native/'directx').glob('*.h'):
        text = p.read_text(errors='replace')
        for name, body in re.findall(r'typedef struct (\w+)Vtbl\s*\{(.*?)\}\s*\w+Vtbl;', text, re.S):
            if name.startswith(('ID3D11', 'IDXGI')):
                names = re.findall(r'STDMETHODCALLTYPE\s*\*\s*(\w+)\s*\)', body)
                if names:
                    result[name] = names
                    signatures=re.findall(r'STDMETHODCALLTYPE\s*\*\s*\w+\s*\)\s*\((.*?)\);',body,re.S)
                    if arities is not None:
                        if len(signatures)!=len(names):raise ValueError('SDK signature count '+name)
                        for slot,parameters in enumerate(signatures):arities[(name,slot)]=len(parameters.split(','))
    assert len(result['ID3D11Device']) == 43
    assert len(result['ID3D11DeviceContext']) == 115
    assert result['ID3D11Device'][5] == 'CreateTexture2D'
    assert result['ID3D11DeviceContext'][48] == 'UpdateSubresource'
    return result


def sdk_iids(native):
    result = {}
    for p in list((native/'directx').glob('*.h'))+list((native/'windows').glob('unknwn.h')):
        for name, args in re.findall(r'DEFINE_GUID\(IID_(\w+),([^;]+)\);', p.read_text(errors='replace')):
            try: nums = [int(x.strip(), 0) for x in args.split(',')]
            except ValueError: continue
            if len(nums) == 11:
                result[struct.pack('<IHH8B', *nums)] = name
    return result


def mnemonic(ins):
    # Capstone includes the MPX BND prefix in its printed mnemonic.
    return ins.mnemonic.split()[-1]


def inventory_profiles(path, methods):
    """Audited source-dispatch table, checked against independent SDK order."""
    family=None;profiles={}
    for line in path.read_text().splitlines():
        if line.startswith('## '):
            found=re.match(r'## (ID\w+) vtable',line)
            family=found[1] if found else None
        if family and re.match(r'\|\d+\|',line):
            _,slot,name,profile,_=line.split('|',4);slot=int(slot)
            key=(family,slot)
            if key in profiles:raise ValueError(f'duplicate inventory slot {family}:{slot}')
            names=methods.get(family,[])
            if slot<len(names) and name.split(' (')[0]!=names[slot]:
                raise ValueError(f'SDK/inventory mismatch {family}:{slot} {name} != {names[slot]}')
            profiles[key]={'status':profile.split(';')[0].split(' ')[0].lower(),'profile':profile}
    for family in TARGET_INTERFACES:
        if any(k[0]==family for k in profiles):
            missing=[slot for slot in range(len(methods[family])) if (family,slot) not in profiles]
            if missing:raise ValueError(f'missing inventory slots {family}: {missing}')
    return profiles


class State:
    def __init__(self, regs=None):
        self.regs = dict(regs or {})
        self.regs.setdefault('rsp', ('stack', 0))
        self.mem = {}
        self.bytes = {}
    def copy(self):
        x = State(); x.regs = dict(self.regs); x.mem = dict(self.mem); x.bytes = dict(self.bytes); return x
    def signature(self): return self.regs, self.mem, self.bytes
    def merge(self, other):
        """Only facts true on every predecessor survive a control-flow join."""
        changed = False
        for name in ('regs', 'mem', 'bytes'):
            old = getattr(self, name)
            kept = {k:v for k,v in old.items() if k in getattr(other, name) and getattr(other, name)[k] == v}
            changed |= kept != old
            setattr(self, name, kept)
        return changed


class Analyzer:
    def __init__(self, image, methods, iids=None, arities=None):
        self.image, self.methods = image, methods
        self.iids = iids or {}
        self.arities = arities or {}
        self.calls = {}
        self.direct_args = collections.defaultdict(dict)
        self.descriptors = {}
        self.incomplete_functions = set()
        self.phase = 'cfg'
        self.ranges = {lo:hi for lo,hi,*rest in getattr(image, 'unwind_ranges', lambda:[])()}
        self.leaf_cache = {}
        self.imports = {int(s['iat'], 16):s['name'] for d in image.imports() for s in d['symbols']}
        self.ro = [(image.base+s.VirtualAddress, image.base+s.VirtualAddress+s.Misc_VirtualSize)
                   for s in image.pe.sections if not s.Characteristics & (0x80000000 | 0x20000000)]

    def address(self, ins, op, state):
        m = op.mem
        if m.segment:return None
        v = const(ins.address+ins.size) if ins.reg_name(m.base) == 'rip' else state.regs.get(canonical(ins.reg_name(m.base))) if m.base else const(0)
        if m.index:
            i = number(state.regs.get(canonical(ins.reg_name(m.index))))
            if i is None: return None
            v = add(v, i*m.scale)
        return add(v, m.disp)

    def load(self, addr, size, state):
        if addr is None: return None
        if size == 8 and number(addr) in self.imports: return const(number(addr))
        if size == 8 and number(addr) in RECEIVERS:
            return ('interface', RECEIVERS[number(addr)])
        if (addr, size) in state.mem: return state.mem[(addr, size)]
        values = [state.bytes.get(add(addr, i)) for i in range(size)]
        if all(v is not None for v in values): return const(int.from_bytes(bytes(values), 'little'))
        if addr[0] == 'interface' and size == 8: return ('vtable', addr[1])
        if addr[0] == 'offset' and addr[1][0] == 'vtable' and size == 8 and 0 <= addr[2] <= 143*8 and addr[2] % 8 == 0:
            return ('method', addr[1][1], addr[2]//8)
        if addr[0] == 'vtable' and size == 8: return ('method', addr[1], 0)
        n = number(addr)
        if n is not None and size <= 16 and any(lo <= n and n+size <= hi for lo, hi in self.ro):
            return const(int.from_bytes(self.image.read(n, size), 'little')) if size <= 8 else ('blob', self.image.read(n, size))
        # Preserve an opaque pointer expression for alias tracking. This is
        # never a COM type; only a typed import/method output can give it one.
        return ('load', addr, size) if size == 8 else None

    def read(self, ins, op, state):
        if op.type == X86_OP_REG: return state.regs.get(canonical(ins.reg_name(op.reg)))
        if op.type == X86_OP_IMM: return const(op.imm)
        if op.type == X86_OP_MEM: return self.load(self.address(ins, op, state), op.size, state)
        return None

    def store(self, addr, size, val, state):
        if addr is None: return
        # Invalidate overlapping typed/scalar stores before publishing new bytes.
        for key in list(state.mem):
            old, length = key
            if any(add(old,i) == add(addr,j) for i in range(length) for j in range(size)):
                del state.mem[key]
        for i in range(size): state.bytes.pop(add(addr, i), None)
        if val is None: return
        state.mem[(addr, size)] = val
        if val[0] in ('const', 'blob'):
            b = (val[1] & ((1 << (size*8))-1)).to_bytes(size, 'little') if val[0] == 'const' else val[1][:size]
            for i, x in enumerate(b): state.bytes[add(addr, i)] = x

    def write(self, ins, op, val, state):
        if op.type == X86_OP_MEM: self.store(self.address(ins, op, state), op.size, val, state)
        elif op.type == X86_OP_REG:
            r = canonical(ins.reg_name(op.reg))
            if op.size < 4 or (op.size < 8 and val and val[0] != 'const'): val = None  # partial or narrowed pointer values are not COM identities
            if val is not None and val[0] == 'const' and op.size <= 8: val = const(val[1] & ((1 << (8*op.size))-1))
            if val is None: state.regs.pop(r, None)
            else: state.regs[r] = val

    def arg(self, i, state):
        return state.regs.get(ARG_REGS[i]) if i < 4 else self.load(add(state.regs.get('rsp'), 0x20+(i-4)*8), 8, state)

    def descriptor(self, ins, family, slot, state):
        name = self.methods.get(family, [])
        if slot >= len(name): return
        name = name[slot]
        layouts = {
            'CreateBuffer': (1, ['ByteWidth','Usage','BindFlags','CPUAccessFlags','MiscFlags','StructureByteStride']),
            'CreateTexture1D': (1, ['Width','MipLevels','ArraySize','Format','Usage','BindFlags','CPUAccessFlags','MiscFlags']),
            'CreateTexture2D': (1, ['Width','Height','MipLevels','ArraySize','Format','SampleCount','SampleQuality','Usage','BindFlags','CPUAccessFlags','MiscFlags']),
            'CreateTexture3D': (1, ['Width','Height','Depth','MipLevels','Format','Usage','BindFlags','CPUAccessFlags','MiscFlags']),
            'CreateShaderResourceView': (2, ['Format','ViewDimension','Union0','Union1','Union2','Union3']),
            'CreateRenderTargetView': (2, ['Format','ViewDimension','Union0','Union1','Union2']),
            'CreateDepthStencilView': (2, ['Format','ViewDimension','Flags','Union0','Union1','Union2']),
        }
        if family != 'ID3D11Device' or name not in layouts: return
        arg, fields = layouts[name]; addr = self.arg(arg, state)
        values = {f:number(self.load(add(addr, i*4), 4, state)) for i, f in enumerate(fields)}
        item = {'callsite':hex(ins.address), 'method':name, 'null_descriptor':None if addr is None else number(addr) == 0,
                'fields':values, 'kind':'static constants reaching this call; unknown fields are null'}
        self.descriptors[(ins.address, family, slot)] = item

    def record(self, ins, family, slot, function, state):
        if family not in self.methods or slot >= len(self.methods[family]): return
        item = {'callsite':hex(ins.address), 'function':hex(function), 'interface':family, 'slot':slot,
                'vtable_byte_offset':slot*8, 'method':self.methods[family][slot], 'static_only':True}
        item['sdk_argument_count_including_this']=self.arities.get((family,slot))
        item['typed_arguments'] = {str(i):self.arg(i, state)[1] for i in range(self.arities.get((family,slot),1))
                                   if self.arg(i, state) and self.arg(i, state)[0] == 'interface'}
        if family == 'ID3D11DeviceContext' and slot == 14:
            item['map_type'] = number(self.arg(3, state))
            item['map_flags'] = number(self.arg(4, state))
        if self.methods[family][slot] == 'QueryInterface':
            iid=number(self.arg(1,state))
            item['query_interface_requested']=self.iids.get(self.image.read(iid,16)) if iid is not None and any(lo<=iid and iid+16<=hi for lo,hi in self.ro) else None
        item['analysis'] = self.phase
        key = (ins.address, family, slot)
        if key not in self.calls or self.phase == 'cfg':self.calls[key] = item
        if self.phase == 'cfg':self.descriptor(ins, family, slot, state)

    def call(self, ins, target, function, state):
        method = target if target and target[0] == 'method' else None
        if method:
            family, slot = method[1:]
            receiver = self.arg(0, state)
            if receiver != ('interface', family): method = None
            else: self.record(ins, family, slot, function, state)
        # Capture typed direct-call arguments for a bounded interprocedural pass.
        address = number(target)
        if address is not None and self.image.executable(address):
            for r in ARG_REGS:
                v = state.regs.get(r)
                if v and v[0] == 'interface': self.direct_args[address][r] = v
        import_name = self.imports.get(address)
        outputs = []
        if import_name == 'CreateDXGIFactory':
            iid = number(self.arg(0, state))
            if iid is not None and any(lo <= iid and iid+16 <= hi for lo, hi in self.ro):
                family = self.iids.get(self.image.read(iid, 16))
                if family in self.methods: outputs = [(1, family)]
        elif import_name == 'D3D11CreateDeviceAndSwapChain': outputs = [(8, 'IDXGISwapChain'), (9, 'ID3D11Device'), (11, 'ID3D11DeviceContext')]
        elif method:
            family, slot = method[1:]
            name = self.methods[family][slot]
            if family == 'ID3D11Device' and name == 'GetImmediateContext': outputs = [(1, 'ID3D11DeviceContext')]
            elif family == 'ID3D11DeviceContext' and name == 'GetDevice': outputs = [(1, 'ID3D11Device')]
            elif family == 'IDXGIFactory' and name == 'EnumAdapters': outputs = [(2, 'IDXGIAdapter')]
            elif family == 'IDXGIAdapter' and name == 'EnumOutputs': outputs = [(2, 'IDXGIOutput')]
            elif name == 'QueryInterface':
                iid = number(self.arg(1, state))
                if iid is not None and any(lo <= iid and iid+16 <= hi for lo, hi in self.ro):
                    family = self.iids.get(self.image.read(iid, 16))
                    if family in self.methods: outputs = [(2, family)]
            elif family == 'ID3D11Device':
                created = {'CreateBuffer':'ID3D11Buffer','CreateTexture1D':'ID3D11Texture1D',
                           'CreateTexture2D':'ID3D11Texture2D','CreateTexture3D':'ID3D11Texture3D',
                           'CreateShaderResourceView':'ID3D11ShaderResourceView',
                           'CreateRenderTargetView':'ID3D11RenderTargetView',
                           'CreateUnorderedAccessView':'ID3D11UnorderedAccessView',
                           'CreateDepthStencilView':'ID3D11DepthStencilView'}
                if name in created: outputs = [(3, created[name])]
        output_addrs = [(self.arg(i, state), f) for i, f in outputs]
        # Opaque calls may mutate local structures passed by address. Do not
        # publish stale descriptor constants after such a call. Known COM
        # output pointer cells are invalidated even when their type is unknown.
        if not method and not import_name:
            if any(self.arg(i, state) and self.arg(i, state)[0] == 'stack' for i in range(8)):
                state.mem = {k:v for k,v in state.mem.items() if k[0][0] != 'stack'}
                state.bytes = {k:v for k,v in state.bytes.items() if k[0] != 'stack'}
        elif method and method[1] == 'ID3D11Device' and self.methods[method[1]][method[2]].startswith('Create'):
            # Factory output is the final argument, with different argument
            # counts for shaders/states. Only resource/view factories above
            # are currently summarized; retain no prior value in their output.
            if outputs:
                for addr, family in output_addrs: self.store(addr, 8, None, state)
        # MSVC's stack-probe helper uses a private convention: RAX is the
        # incoming allocation size and is not clobbered. Derive preservation
        # from a bounded, completely decoded, call-free body; never hard-code
        # a helper address or assume the normal Win64 volatile rule proves it.
        preserved = self.leaf_preserved(address) if import_name is None else set()
        for r in VOLATILE:
            if r not in preserved:state.regs.pop(r, None)
        for i in range(6): state.regs.pop('xmm'+str(i), None)
        for addr, family in output_addrs:
            self.store(addr, 8, ('interface', family), state)

    def leaf_preserved(self, address):
        if address in self.leaf_cache:return self.leaf_cache[address]
        result=set();hi=self.ranges.get(address)
        if hi is not None and 0<hi-address<=1024:
            instructions=list(self.image.decoder.disasm(self.image.read(address,hi-address),address))
            valid=sum(i.size for i in instructions)==hi-address
            written=set()
            for i in instructions:
                if i.group(capstone.CS_GRP_CALL):valid=False
                if i.group(capstone.CS_GRP_JUMP):
                    if len(i.operands)!=1 or i.operands[0].type!=X86_OP_IMM or not address<=i.operands[0].imm<hi:valid=False
                try:written.update(canonical(i.reg_name(r)) for r in i.regs_access()[1])
                except capstone.CsError:valid=False
            if valid and any(i.group(capstone.CS_GRP_RET) for i in instructions):result=set(VOLATILE)-written
        self.leaf_cache[address]=result
        return result

    def step(self, ins, function, state):
        ops, m = ins.operands, mnemonic(ins)
        if m in ('call', 'jmp') and len(ops) == 1:
            if ops[0].type == X86_OP_MEM:
                a = self.address(ins, ops[0], state)
                # Import calls load an IAT address; retain that address as the
                # resolved imported function identifier, without reading it.
                v = const(number(a)) if number(a) in self.imports else self.read(ins, ops[0], state)
            else: v = self.read(ins, ops[0], state)
            if m == 'call' or (v and v[0] == 'method'): self.call(ins, v, function, state)
            return
        if m == 'push' and len(ops) == 1:
            v = self.read(ins, ops[0], state);state.regs['rsp'] = add(state.regs.get('rsp'), -8);self.store(state.regs.get('rsp'), 8, v, state);return
        if m == 'pop' and len(ops) == 1:
            v = self.load(state.regs.get('rsp'), 8, state);self.write(ins, ops[0], v, state);state.regs['rsp'] = add(state.regs.get('rsp'), 8);return
        if m == 'lea' and len(ops) == 2:
            self.write(ins, ops[0], self.address(ins, ops[1], state), state);return
        if m in ('movss','movsd') and len(ops) == 2 and ops[0].type == X86_OP_REG and ops[1].type == X86_OP_REG:
            self.write(ins, ops[0], None, state);return
        if m in ('mov','movaps','movups','movdqa','movdqu','movq','movd','movss','movsd') and len(ops) == 2:
            self.write(ins, ops[0], self.read(ins, ops[1], state), state);return
        if m in ('movzx','movsxd','movsx') and len(ops) == 2:
            v = number(self.read(ins, ops[1], state))
            if v is not None and m != 'movzx' and v & (1 << (ops[1].size*8-1)): v -= 1 << (ops[1].size*8)
            self.write(ins, ops[0], const(v) if v is not None else None, state);return
        if m in ('xor','pxor','xorps','xorpd','sub') and len(ops) == 2 and ops[0].type == X86_OP_REG and ops[1].type == X86_OP_REG and ops[0].reg == ops[1].reg:
            self.write(ins, ops[0], const(0), state);return
        if m in ('add','sub','and','or','shl','sal','shr','imul') and len(ops) == 2:
            a,b = self.read(ins, ops[0], state), number(self.read(ins, ops[1], state));v = None
            if b is not None:
                if m in ('add','sub'):v = add(a, b if m == 'add' else -b)
                elif number(a) is not None:
                    x = number(a)
                    if m == 'and':v=const(x & b)
                    elif m == 'or':v=const(x | b)
                    elif m in ('shl','sal'):v=const(x << (b & 63))
                    elif m == 'shr':v=const(x >> (b & 63))
                    elif m == 'imul':v=const(x*b)
            self.write(ins, ops[0], v, state);return
        # Unknown instructions must kill written registers, not preserve stale
        # interface types. Also invalidate explicit memory outputs.
        try: written = ins.regs_access()[1]
        except capstone.CsError: written = []
        for r in written:
            name = canonical(ins.reg_name(r))
            if name not in ('rflags','eflags','rip'):state.regs.pop(name, None)
        for op in ops:
            if op.type == X86_OP_MEM and op.access & capstone.CS_AC_WRITE:
                self.store(self.address(ins, op, state), op.size, None, state)

    def function(self, lo, hi, initial=None):
        insns = list(self.image.decoder.disasm(self.image.read(lo, hi-lo), lo))
        if not insns: return
        by_pc = {i.address:i for i in insns}
        if sum(i.size for i in insns) != hi-lo:self.incomplete_functions.add(lo)
        entry = {r:('input', lo, r) for r in
                 ('rax','rcx','rdx','rbx','rbp','rsi','rdi','r8','r9','r10','r11','r12','r13','r14','r15')}
        entry.update(initial or {})
        incoming = {lo:State(entry)};queue = collections.deque([lo]);visits = collections.Counter()
        while queue:
            pc=queue.popleft();ins=by_pc.get(pc)
            if ins is None:continue
            visits[pc]+=1
            if visits[pc] > 24:self.incomplete_functions.add(lo);continue
            state=incoming[pc].copy();self.step(ins, lo, state)
            successors=[];fall=ins.address+ins.size
            if ins.group(capstone.CS_GRP_RET) or mnemonic(ins) in ('int3','ud2'):continue
            if ins.group(capstone.CS_GRP_JUMP):
                if ins.operands and ins.operands[0].type == X86_OP_IMM:successors.append(ins.operands[0].imm)
                if mnemonic(ins) != 'jmp':successors.append(fall)
            else:successors.append(fall)
            for succ in successors:
                if succ not in by_pc:continue
                if succ not in incoming:incoming[succ]=state.copy();queue.append(succ)
                elif incoming[succ].merge(state):queue.append(succ)

    def root_window(self, root, owner, budget=64):
        """Follow a bounded rooted slice even in leaf/chained-code gaps.

        Never start from a guessed COM type: the actual instruction at root
        must reload a known global/import. Descriptor extraction stays with
        the full function/CFG pass, where frame offsets are known.
        """
        pending=collections.deque([(root,State(),0)])
        visited=set();self.phase='root_window'
        while pending:
            pc,state,steps=pending.popleft()
            if pc in visited or steps>=budget or not self.image.executable(pc):continue
            visited.add(pc)
            try:ins=self.image.decode(pc)
            except ValueError:continue
            self.step(ins,owner,state)
            if ins.group(capstone.CS_GRP_RET) or mnemonic(ins) in ('int3','ud2'):continue
            # This slice is for the receiver's next call only. Opaque calls
            # kill volatile facts; new receiver loads are independent roots.
            if mnemonic(ins)=='call':continue
            fall=pc+ins.size
            if ins.group(capstone.CS_GRP_JUMP):
                if ins.operands and ins.operands[0].type==X86_OP_IMM:pending.append((ins.operands[0].imm,state.copy(),steps+1))
                if mnemonic(ins)!='jmp':pending.append((fall,state,steps+1))
            else:pending.append((fall,state,steps+1))
        self.phase='cfg'


def candidates(image):
    """Whole-executable linear sweep, including outside unwind intervals.

    Complete for THIS decode strategy only; embedded code/data, computed slot
    offsets, opaque register calls and decode gaps remain unresolved.
    """
    d=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_64);d.skipdata=True
    calls=[];roots=set();import_sites=set();gaps=0;instructions=0
    imports={int(s['iat'],16):s['name'] for dll in image.imports() for s in dll['symbols']}
    graphics_imports={'CreateDXGIFactory','D3D11CreateDeviceAndSwapChain'}
    thunks={};direct=[]
    for lo,hi in image.code:
        for a,size,m,o in d.disasm_lite(image.read(lo,hi-lo),lo):
            m=m.split()[-1]
            instructions+=1
            if m == '.byte':gaps+=1
            if m in ('call','jmp'):
                q=re.fullmatch(r'qword ptr \[([a-z0-9]+)(?: \+ (0x[0-9a-f]+))?\]',o)
                if q and q[1]!='rip' and int(q[2] or '0',0)%8==0 and int(q[2] or '0',0)<256*8:
                    calls.append({'callsite':hex(a),'vtable_slot_candidate':int(q[2] or '0',0)//8,'interface':'unknown','kind':m})
                elif o.startswith('0x'):
                    direct.append((a,int(o,16)))
                elif not o.startswith('qword ptr [rip '):
                    calls.append({'callsite':hex(a),'vtable_slot_candidate':None,'interface':'unknown','kind':m})
            if m in ('mov','lea') and 'rip ' in o:
                q=re.search(r'\[rip ([+-]) (0x[0-9a-f]+)\]',o)
                if q:
                    target=a+size+int(q[2],16)*(1 if q[1]=='+' else -1)
                    if target in RECEIVERS:roots.add(a)
                    if imports.get(target) in graphics_imports:import_sites.add(a)
            if m in ('call','jmp') and 'rip ' in o:
                q=re.search(r'\[rip ([+-]) (0x[0-9a-f]+)\]',o)
                if q:
                    target=a+size+int(q[2],16)*(1 if q[1]=='+' else -1)
                    if m=='jmp' and target in imports:thunks[a]=imports[target]
                    if target in imports and imports[target] in graphics_imports:import_sites.add(a)
                    if target not in imports:calls.append({'callsite':hex(a),'vtable_slot_candidate':None,'interface':'unknown','kind':m})
    import_sites.update(a for a,target in direct if thunks.get(target) in graphics_imports)
    return calls,roots|import_sites,thunks,{'linear_instructions_or_data':instructions,'skipdata_events':gaps}


def run(image, native, inventory=None):
    if inventory:inventory=inventory.resolve()
    if image.sha256 != IMAGE_SHA:raise ValueError('receiver seeds require the exact accepted GOG executable SHA256')
    arities={};methods=sdk_methods(native,arities);a=Analyzer(image,methods,sdk_iids(native),arities)
    assert arities[('ID3D11DeviceContext',14)]==6
    assert arities[('ID3D11DeviceContext',47)]==3
    assert arities[('IDXGISwapChain',14)]==2
    profiles=inventory_profiles(inventory,methods) if inventory else {}
    ranges=sorted(set((lo,hi) for lo,hi,u in image.unwind_ranges()));starts=[lo for lo,hi in ranges]
    calls,roots,thunks,stats=candidates(image);selected={}
    a.imports.update(thunks)
    for address in roots:
        index=bisect.bisect_right(starts,address)-1
        if index>=0 and ranges[index][0]<=address<ranges[index][1]:selected[ranges[index][0]]=ranges[index][1]
    # First analyze known graphics globals/imports; then propagate typed COM
    # parameters to directly called functions for up to four explicit rounds.
    for lo,hi in selected.items():a.function(lo,hi)
    analyzed=set(selected);rounds=0
    for rounds in range(1,5):
        pending=[(lo,regs) for lo,regs in a.direct_args.items() if lo not in analyzed]
        if not pending:break
        for lo,regs in pending:
            index=bisect.bisect_left(starts,lo)
            if index<len(ranges) and ranges[index][0]==lo:
                a.function(lo,ranges[index][1],regs);analyzed.add(lo)
    for root in sorted(roots):
        index=bisect.bisect_right(starts,root)-1
        owner=ranges[index][0] if index>=0 and root<ranges[index][1] else root
        a.root_window(root,owner)
    typed=sorted(a.calls.values(),key=lambda x:(int(x['callsite'],16),x['interface']))
    for item in typed:
        family,slot=item['interface'],item['slot']
        item['bridge']=profiles.get((family,slot),{'status':'see-object-profile','profile':'Resource/view family: see guest_bridge_inventory.md object-method table'})
        if family in ('IDXGIDevice','ID3D11InfoQueue'):
            item['bridge']={'status':'stop','profile':'This interface is not exposed; its original QueryInterface request stops before producing a guest proxy.'}
        request=item.get('query_interface_requested')
        admitted_qi={'ID3D11Device':{'IUnknown','ID3D11Device','ID3D11DeviceContext','IDXGIDevice1'},
                     'ID3D11DeviceContext':{'IUnknown','ID3D11Device','ID3D11DeviceContext'},
                     'IDXGIFactory':{'IUnknown','IDXGIFactory'}}
        if request and family in admitted_qi and request not in admitted_qi[family]:
            item['known_profile_rejection']='QueryInterface IID '+request+' is an explicit stop in this bridge'
        item['call_admission_verified']=False
        fixed={'ID3D11Device':(0x7005000000,0),'ID3D11DeviceContext':(0x7005000000,1),
               'IDXGISwapChain':(0x7005000000,8),'IDXGIFactory':(0x7006000000,0),
               'IDXGIAdapter':(0x7006000000,2),'IDXGIOutput':(0x7006000000,3)}
        if family in fixed:
            base,index=fixed[family];item['bridge_thunk']=hex(base+index*4096+slot*16)
        else:item['bridge_thunk']='allocation-dependent; (bank + object-index*4096 + slot*16)'
    sites={x['callsite'] for x in typed}
    unresolved=[x for x in calls if x['callsite'] not in sites]
    summary={family:dict(sorted(collections.Counter(x['slot'] for x in typed if x['interface']==family).items())) for family in TARGET_INTERFACES}
    source_dir=Path(__file__).resolve().parent
    source_hashes={str(p.relative_to(source_dir)):hashlib.sha256(p.read_bytes()).hexdigest() for p in
                   (source_dir/'d3d11/guest_bridge.hpp',source_dir/'d3d11/dxgi_guest_api.cpp',source_dir/'d3d11/guest_slots.h')}
    if inventory:source_hashes[str(inventory.relative_to(source_dir))]=hashlib.sha256(inventory.read_bytes()).hexdigest()
    return {
        'schema':1,'input_sha256':image.sha256,'image_base':hex(image.base),
        'seed_receivers':{hex(k):v for k,v in RECEIVERS.items()},
        'static_only':True,'runtime_or_gameplay_coverage':False,
        'bridge_source_sha256':source_hashes,
        'registry':{'capacity':32768,'legacy_capacity':4096,'d3d11_bank0':['0x7005000000','0x7006000000'],
                    'd3d11_overflow':['0x700a000000','0x7011000000'],'dxgi':['0x7006000000','0x7006004000'],
                    'ranges_end_exclusive':True,'slot_bytes':8,'thunk_stride':16,'object_thunk_stride':4096},
        'statistics':dict(stats,unwind_intervals=len(ranges),root_references=len(roots),analyzed_functions=len(analyzed),typed_call_sites=len(sites),typed_interface_calls=len(typed),unresolved_indirect_candidates=len(unresolved),interprocedural_rounds=rounds),
        'methods':{k:v for k,v in methods.items() if k in TARGET_INTERFACES or k.startswith('IDXGI')},'slot_counts':summary,
        'bridge_profiles':{family:[dict(slot=slot,method=methods[family][slot],**profiles[(family,slot)])
                                    for slot in range(len(methods[family])) if (family,slot) in profiles]
                           for family in TARGET_INTERFACES if family in methods},
        'typed_calls':typed,'creation_descriptors':sorted(a.descriptors.values(),key=lambda x:int(x['callsite'],16)),
        'unresolved_indirect_candidates':unresolved,
        'incomplete_function_addresses':[hex(x) for x in sorted(a.incomplete_functions)],
        'limitations':[
            'Not a proof of every D3D call: every untyped indirect candidate remains explicit.',
            'Rooted analysis uses PE unwind ranges; leaf/non-unwind bodies, jump-table successors and opaque interprocedural outputs may be missed.',
            'CFG join intersects facts; bounded 24 visits/instruction and four typed-argument rounds. Loop-dependent descriptors remain unknown.',
            'A 64-instruction slice from each typed receiver/import load supplements chained/leaf-code gaps; it does not infer descriptor constants.',
            'Completely decoded call-free functions <=1024 bytes can preserve registers they never write; no stack-probe address or runtime behavior is patched.',
            'Linear-sweep unknown candidates include unrelated C++ vtables and possible embedded data; slot numbers alone are never interface attribution.',
            'Receiver seeds apply only to the exact accepted executable and derive from prior original graphics observations.',
            'No shader GPU execution, original Helgen rendering, prefix rerun, or Android execution follows from this static census.'
        ]}


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('image',type=Path);p.add_argument('--native-include',type=Path,required=True);p.add_argument('--out',type=Path,required=True)
    p.add_argument('--inventory',type=Path,default=Path(__file__).resolve().parent/'d3d11/guest_bridge_inventory.md')
    args=p.parse_args();result=run(Image(args.image),args.native_include,args.inventory)
    args.out.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result['statistics'],sort_keys=True))
if __name__=='__main__':main()
