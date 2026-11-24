"""Read-only bounded Skyrim XAudio2 virtual-call census; metadata only output.

The original exe does not contain provider-generated 0x7009... thunk addresses.
We recover literal slot offsets and receiver provenance instead. Exact matching
of a slot number alone is NOT sufficient to identify an audio call. This
conservative census reports unresolved calls separately and makes no dynamic
execution or whole-program indirect-pointer coverage claim.
"""
import argparse
import collections
import json
from pe64 import Image
from capstone.x86 import X86_OP_MEM, X86_OP_REG, X86_OP_IMM

ENGINE=['QueryInterface','AddRef','Release','GetDeviceCount','GetDeviceDetails','Initialize','RegisterForCallbacks','UnregisterForCallbacks','CreateSourceVoice','CreateSubmixVoice','CreateMasteringVoice','StartEngine','StopEngine','CommitChanges','GetPerformanceData','SetDebugConfiguration']
VOICE=['GetVoiceDetails','SetOutputVoices','SetEffectChain','EnableEffect','DisableEffect','GetEffectState','SetEffectParameters','GetEffectParameters','SetFilterParameters','GetFilterParameters','SetOutputFilterParameters','GetOutputFilterParameters','SetVolume','GetVolume','SetChannelVolumes','GetChannelVolumes','SetOutputMatrix','GetOutputMatrix','DestroyVoice','Start','Stop','SubmitSourceBuffer','FlushSourceBuffers','Discontinuity','ExitLoop','GetState','SetFrequencyRatio','GetFrequencyRatio','SetSourceSampleRate']
SHA='9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
# RTTI-backed BSXAudio2Audio and BSXAudio2GameSound method neighborhoods.
# This includes local source factory/stream helpers and exception fragments.
LO=0x140cbe590; HI=0x140cc2d60
SUBMIX_GLOBAL=0x1431cbb80


def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('exe');p.add_argument('output');args=p.parse_args()
    image=Image(args.exe);assert image.sha256==SHA
    rows=[];unknown=[];all_count=collections.Counter();roots=0
    def regname(ins,r):
        n=ins.reg_name(r) or ""
        if n.startswith('e') and len(n)==3:return 'r'+n[1:]
        if n.endswith('d') and n[1:-1].isdigit():return n[:-1]
        return n
    for lo,hi,_ in image.unwind_ranges():
        if not LO<=lo<HI:continue
        insns=list(image.decoder.disasm(image.read(lo,hi-lo),lo))
        # The audio-neighborhood unwind scan counts possible slot calls but assigns
        # interface names only within independently identified audio methods.
        scoped=LO<=lo<HI
        if scoped:roots+=1
        regs={'rcx':('this',)};memory={};previous=[]
        def address(ins,op):
            m=op.mem
            if m.base==0:return ('abs',m.disp)
            if ins.reg_name(m.base)=='rip':return ('abs',ins.address+ins.size+m.disp)
            return ('addr',regs.get(regname(ins,m.base),('unknown',)),m.disp,m.index,m.scale)
        def value(ins,op):
            if op.type==X86_OP_REG:return regs.get(regname(ins,op.reg),('unknown',))
            if op.type==X86_OP_IMM:return ('imm',op.imm)
            if op.type!=X86_OP_MEM:return ('unknown',)
            a=address(ins,op)
            m=op.mem;v=regs.get(regname(ins,m.base),('unknown',))
            if a==('abs',SUBMIX_GLOBAL):return ('voice','submix','original CreateSubmixVoice output global 0x1431cbb80')
            if scoped and op.size==8 and not m.index:
                if 0x140cc0b60<=lo and m.disp==0x128:return ('voice','source','BSXAudio2GameSound source field +0x128')
                if lo<0x140cbf990 and m.disp==0x50:return ('engine','BSXAudio2Audio engine field +0x50')
                if lo<0x140cbf990 and m.disp==0x58:return ('voice','mastering','BSXAudio2Audio mastering field +0x58')
            if a in memory:return memory[a]
            if m.disp==0 and not m.index and v[0] in ('voice','engine'):return ('vtable',v)
            if v[0]=='vtable' and not m.index and 0<=m.disp<29*8 and m.disp%8==0:return ('method',v[1],m.disp//8)
            return ('load',a)
        for ins in insns:
            ops=ins.operands
            if ins.mnemonic in ('call','jmp') and len(ops)==1:
                op=ops[0];target=value(ins,op);slot=None
                if op.type==X86_OP_MEM and op.mem.base and not op.mem.index and 0<=op.mem.disp<29*8 and op.mem.disp%8==0:
                    slot=op.mem.disp//8;all_count[slot]+=1
                if target[0]=='method' and scoped:
                    obj,slot=target[1:];engine=obj[0]=='engine';names=ENGINE if engine else VOICE
                    if slot<len(names):
                        row=dict(callsite=hex(ins.address),function=hex(lo),slot=slot,method=('IXAudio2::' if engine else 'IXAudio2SourceVoice::' if slot>=19 else 'IXAudio2Voice::')+names[slot],receiver_kind='engine' if engine else obj[1],provenance=obj[-1],thunk=hex((0x7009000000 if engine else 0x7009001000)+slot*16),authority='static-receiver-inference')
                        rows.append(row)
                        if engine and slot in (8,9,10):
                            out=regs.get('rdx');kind={8:'source',9:'submix',10:'mastering'}[slot]
                            if out and out[0] in ('abs','addr'):memory[out]=('voice',kind,'same-function original '+names[slot]+' output')
                elif scoped and (slot is not None or (op.type==X86_OP_REG)):
                    unknown.append(dict(callsite=hex(ins.address),function=hex(lo),slot=slot,method=None,reason='receiver not established as an XAudio2 object'))
                if ins.mnemonic=='call':
                    for r in ('rax','rcx','rdx','r8','r9','r10','r11'):regs.pop(r,None)
            elif ins.mnemonic in ('mov','movabs') and len(ops)==2:
                val=value(ins,ops[1])
                if ops[0].type==X86_OP_REG:
                    regs[regname(ins,ops[0].reg)]=val if ops[0].size==8 else ('unknown',)
                elif ops[0].type==X86_OP_MEM:memory[address(ins,ops[0])]=val
            elif ins.mnemonic=='lea' and len(ops)==2 and ops[0].type==X86_OP_REG and ops[1].type==X86_OP_MEM:
                regs[regname(ins,ops[0].reg)]=address(ins,ops[1])
            elif ins.mnemonic not in ('cmp','test','push','pop','nop'):
                try:
                    _,written=ins.regs_access()
                    for r in written:regs.pop(regname(ins,r),None)
                except Exception:pass
            previous.append(ins)
    # Reviewed cross-fragment/parameter flows the local register pass cannot
    # recover. Each site is re-decoded and its literal vtable slot checked.
    reviewed={
        0x140cbeaa3:('engine',5,'CoCreateInstance output, original IXAudio2 IID; Initialize result stored in engine field'),
        0x140cbeac3:('engine',2,'same CoCreateInstance output on failed Initialize branch'),
        0x140cbebff:('engine',10,'BSXAudio2Audio engine field +0x50; output mastering field +0x58'),
        0x140cbee4c:('submix',18,'voice-array entry created by original CreateSubmixVoice in 0x140cbf600'),
        0x140cbeebc:('submix',18,'second original submix voice-array destruction loop'),
        0x140cbf3e7:('source',18,'voice parameter RDX, passed from BSXAudio2GameSound source field +0x128'),
        0x140cbf43f:('source',0,'voice parameter RDX; caller 0x140cc29c4 supplies source field +0x128'),
        0x140cbf4d1:('source',16,'same typed source-voice parameter; matrix update after GetVoiceDetails'),
        0x140cbf76d:('submix',16,'local output of CreateSubmixVoice at 0x140cbf935, backward success branch'),
        0x140cc20c0:('source',22,'source field +0x128 loaded immediately before chained unwind fragment 0x140cc20ad'),
        0x140cc265b:('source',20,'source receiver carried through the branch from source field +0x128'),
    }
    for site,(kind,slot,reason) in reviewed.items():
        ins=image.decode(site);assert ins.mnemonic=='call' and ins.operands[0].type==X86_OP_MEM and ins.operands[0].mem.disp==slot*8
        engine=kind=='engine';names=ENGINE if engine else VOICE
        rows.append(dict(callsite=hex(site),function=hex(next(lo for lo,hi,_ in image.unwind_ranges() if lo<=site<hi)),slot=slot,method=('IXAudio2::' if engine else 'IXAudio2SourceVoice::' if slot>=19 else 'IXAudio2Voice::')+names[slot],receiver_kind=kind,provenance=reason,thunk=hex((0x7009000000 if engine else 0x7009001000)+slot*16),authority='reviewed-static-receiver-flow'))
    unknown=[x for x in unknown if int(x['callsite'],16) not in reviewed]
    # The original source factory explicitly enables output filters on both
    # fixed sends. Validate those instructions without emitting code bytes.
    for site,disp in [(0x140cbf0a8,0),(0x140cbf0b7,12)]:
        ins=image.decode(site);assert ins.mnemonic=='mov' and ins.operands[0].type==X86_OP_MEM and ins.operands[0].mem.disp==disp and ins.operands[1].type==X86_OP_IMM and ins.operands[1].imm==0x80
    # Candidate review keeps non-XAudio virtual calls separate, rather than
    # inventing interface identities from overlapping slot numbers.
    excluded=[]
    categories=[
        ({0x140cbee62,0x140cbeed2,0x140cbf953,0x140cc0310},'game guest-effect object','Own intrusive refcount at +0x2c and scalar-deleting destructor slot 14; native engine/source interfaces have a different lifetime ABI.'),
        ({int(x['callsite'],16) for x in unknown if x['function']=='0x140cbf4f0'},'game audio-configuration getters','Caller-supplied settings object returns DWORD/float values into game globals; includes XMM0-returning methods, not IXAudio2/Voice methods.'),
        ({0x140cbfdf8},'game singleton destructor','Singleton global 0x1431cbba0, slot 0 scalar-deleting destructor with EDX=1; neither native QueryInterface nor GetVoiceDetails.'),
        ({0x140cc0273,0x140cc029c},'guest XAPO QueryInterface helper','Original IID comparisons select IXAPO/IXAPOParameters, followed by AddRef of the game-implemented effect object.'),
        ({0x140cc0ab4,0x140cc0b36,0x140cc0c2b,0x140cc0d84,0x140cc1028,0x140cc1407,0x140cc2c90,0x140cc2d0f},'game data-source resource destructor','Game resource intrusive refcount at +8, then scalar-deleting destructor slot 0; source-voice pointer is separately stored at GameSound +0x128.'),
        ({0x140cc0e29},'game resource stream query','Resource-stream receiver at nested game data-source +0x10, with byte-count output; not source voice +0x128.'),
        ({0x140cc0f9b},'game resource lookup','Resource-manager receiver returned by 0x140cb1f50 at +0x138; name/output arguments, not an XAudio2 object.'),
        ({0x140cbe930,0x140cc124d,0x140cc1440,0x140cc1449,0x140cc1454,0x140cc1a9b,0x140cc1ba6,0x140cc1cd2,0x140cc248d,0x140cc24ca},'BSXAudio2GameSound self dispatch','GameSound this pointer (or typed GameSound destructor parameter), whose own RTTI-backed vtable is 0x1419a2e50; native source lives at this+0x128.'),
        ({0x140cc17c0,0x140cc2741,0x140cc27a8,0x140cc28ad,0x140cc2971},'game sound descriptor','GameSound descriptor field +0xb8; returns gain/spatial data. Native source field +0x128 is loaded separately at adjacent audio calls.'),
    ]
    for row in unknown:
        matches=[(kind,reason) for sites,kind,reason in categories if int(row['callsite'],16) in sites]
        if matches:
            assert len(matches)==1;kind,reason=matches[0];excluded.append(dict(**row,receiver_category=kind,review=reason,authority='reviewed-static-non-audio-receiver-inference'))
    unknown=[x for x in unknown if x['callsite'] not in {r['callsite'] for r in excluded}]
    rows=sorted({r['callsite']:r for r in rows}.values(),key=lambda r:int(r['callsite'],16))
    methods=collections.Counter(r['method'] for r in rows)
    result=dict(input_sha256=image.sha256,authority='static-analysis',scope=[hex(LO),hex(HI)],scoped_unwind_fragments=roots,resolved_calls=len(rows),distinct_methods=len(methods),source_factory_send_flags=dict(callsite='0x140cbf1d0',fixed_send_count=2,flags='0x80',meaning='XAUDIO2_SEND_USEFILTER'),methods=dict(sorted(methods.items())),calls=rows,excluded_non_xaudio_candidates=excluded,unresolved_candidates=unknown,scoped_possible_slot_call_counts=dict(sorted(all_count.items())),limitations=[
        'The executable has no 0x7009 thunk constants; thunk addresses are provider ABI projections of inferred interface/slot pairs.',
        'Receiver inference uses independently identified BSXAudio2 object neighborhoods, source field +0x128, engine field +0x50, mastering field +0x58 and the original submix output global.',
        'An indirect call with an unresolved receiver is not labeled as an audio method.',
        'Unwind ranges omit some leaf functions. Register spills, cross-function pointer flow, dynamic code and external DLL callers are not exhaustively resolved.',
        'This is a bounded census, not proof that EVERY whole-program XAudio2 call has been found and not execution coverage.'
    ])
    with open(args.output,'w') as f:json.dump(result,f,indent=2);f.write('\n')
    print(json.dumps(dict(resolved_calls=len(rows),distinct_methods=len(methods),unresolved=len(unknown),excluded_non_xaudio=len(excluded),methods=sorted(methods))))


if __name__=='__main__':main()
