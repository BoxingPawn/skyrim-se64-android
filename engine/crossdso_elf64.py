"""Read-only AArch64 helper-call/TLS/PLT census and sampled-leaf attribution.

Counts describe native code and recorded leaf PCs, never execution coverage or
caller attribution. A linker TLS-resolver leaf cannot identify its caller
without a call graph. Ordinary PLT stubs reside in their calling ELF.
"""
from __future__ import annotations
import argparse
import bisect
from collections import Counter
import json
import hashlib
import mmap
from pathlib import Path
import re
import struct


class Elf64:
    def __init__(self, path):
        self.path=Path(path);self.file=self.path.open('rb')
        self.data=mmap.mmap(self.file.fileno(),0,access=mmap.ACCESS_READ)
        h=struct.unpack_from('<16sHHIQQQIHHHHHH',self.data)
        if h[0][:7]!=b'\x7fELF\x02\x01\x01' or h[2]!=183 or h[11]!=64:
            self.close();raise ValueError('little-endian AArch64 ELF64 required')
        self.header=h
        self.sections=[struct.unpack_from('<IIQQQQIIQQ',self.data,h[6]+64*i)for i in range(h[12])]
        names=self.section_data(h[13])
        self.section_names=[self.string(names,s[0])for s in self.sections]
        self.by_name=dict(zip(self.section_names,self.sections))

    @staticmethod
    def string(data,at):
        end=data.find(b'\0',at)
        if end<0:raise ValueError('unterminated ELF string')
        return data[at:end].decode()

    def section_data(self,index):
        s=self.sections[index];return self.data[s[4]:s[4]+s[5]]

    def symbols(self,kind=2):
        for s in self.sections:
            if s[1]!=kind:continue
            if s[9]!=24 or s[5]%24:raise ValueError('invalid ELF symbol stride')
            strings=self.section_data(s[6])
            for offset in range(s[4],s[4]+s[5],24):
                name,info,other,which,address,size=struct.unpack_from('<IBBHQQ',self.data,offset)
                yield {'name':self.string(strings,name),'type':info&15,'binding':info>>4,
                       'visibility':other&3,'section':which,'address':address,'size':size}

    def offset(self,address):
        for s in self.sections:
            if s[1]!=8 and s[2]&2 and s[3]<=address<s[3]+s[5]:return s[4]+address-s[3]
        raise ValueError('unbacked ELF address')

    def close(self):
        if hasattr(self,'data'):self.data.close()
        self.file.close()

    def __enter__(self):return self
    def __exit__(self,*args):self.close()


def signed(value,bits):return value-(1<<bits)if value>>(bits-1)else value


def census64(path):
    with Elf64(path)as e:
        dyn=list(e.symbols(11));relocations=[];plt_got={}
        for name,s in zip(e.section_names,e.sections):
            if s[1]!=4:continue
            if s[9]!=24 or s[5]%24:raise ValueError('invalid ELF RELA stride')
            symbols=list(e.symbols(e.sections[s[6]][1]))
            for at in range(s[4],s[4]+s[5],24):
                address,info,addend=struct.unpack_from('<QQq',e.data,at)
                symbol=info>>32
                row={'kind':info&0xffffffff,'symbol':symbols[symbol]['name'],'address':hex(address)}
                relocations.append(row)
                if name=='.rela.plt':plt_got[address]=row
        plt=e.by_name.get('.plt');stubs=[]
        if plt:
            for at in range(plt[4],plt[4]+plt[5]-12,4):
                a,l,d,b=struct.unpack_from('<4I',e.data,at)
                # The lld non-PAC AArch64 entry (BTI, if any, is separate).
                if a&0x9f00001f!=0x90000010 or l&0xffc003ff!=0xf9400211 or d&0xffc003ff!=0x91000210 or b!=0xd61f0220:continue
                pc=plt[3]+at-plt[4]
                page=(pc&~4095)+(signed((((a>>5)&0x7ffff)<<2)|((a>>29)&3),21)<<12)
                got=page+((l>>10)&0xfff)*8
                if got in plt_got:
                    has_bti=at>plt[4] and struct.unpack_from('<I',e.data,at-4)[0]==0xd503245f
                    stubs.append({'address':hex(pc-4 if has_bti else pc),'symbol':plt_got[got]['symbol'],'bytes':20 if has_bti else 16})
        symbols=list(e.symbols());functions=[s for s in symbols if s['type']==2 and s['size'] and s['section']<len(e.sections)]
        branches=Counter();tail_branches=Counter();mrs=Counter();bti=0;body_bti=0;calls=0;seen_ranges=set()
        plt_by_address={int(s['address'],16):s['symbol']for s in stubs}
        for f in functions:
            s=e.sections[f['section']]
            if not s[2]&4 or f['size']%4:continue
            native_range=(f['address'],f['size'])
            if native_range in seen_ranges:continue
            seen_ranges.add(native_range)
            off=s[4]+f['address']-s[3]
            for i in range(0,f['size'],4):
                word=struct.unpack_from('<I',e.data,off+i)[0]
                if word&0xfc000000==0x94000000:
                    calls+=1;target=f['address']+i+(signed(word&0x3ffffff,26)<<2)
                    if target in plt_by_address:branches[plt_by_address[target]]+=1
                if word&0xfc000000==0x14000000:
                    target=f['address']+i+(signed(word&0x3ffffff,26)<<2)
                    if target in plt_by_address:tail_branches[plt_by_address[target]]+=1
                if word&0xffffffe0==0xd53bd040:
                    name=f['name'];category='cached-body-helper'if name.startswith('se_cached_tls_')else 'body'if name.startswith(('se_f_','se_body_entry_'))else 'compiler-outlined'if name.startswith('OUTLINED_FUNCTION_')else name
                    mrs[category]+=1
                if word in (0xd503245f,0xd503249f,0xd50324df):
                    bti+=1
                    if f['name'].startswith(('se_f_','se_body_entry_')):body_bti+=1
        imported=[s['name']for s in dyn if not s['section']]
        return {'path':str(path),'machine':183,'functions_NOT_coverage':len(functions),
                'plt':{'bytes':plt[5]if plt else 0,'stubs':stubs,'call_sites_NOT_coverage':dict(branches.most_common()),'tail_B_sites_NOT_coverage':dict(tail_branches.most_common())},
                'tls_relocations':dict(Counter(str(r['kind'])for r in relocations if r['kind']in(1028,1029,1030,1031))),
                'tls_symbols':sum(s['type']==6 for s in symbols),'TPIDR_EL0_reads_NOT_coverage':dict(mrs.most_common()),
                'BTI_landing_instructions_NOT_coverage':bti,'body_BTI_landing_instructions_NOT_coverage':body_bti,
                'IFUNC_dynamic_symbols':[s['name']for s in dyn if s['type']==10],
                'range_extension_thunks_NOT_coverage':sum('Thunk_'in s['name']for s in functions),
                'direct_BL_sites_NOT_coverage':calls,
                'runtime_imports':sorted(n for n in imported if n.startswith('se_')),
                'runtime_export_count':sum(bool(s['section'])and s['name'].startswith('se_')for s in dyn),
                'dynamic_exports_sha256':hashlib.sha256(json.dumps(sorted((s['name'],s['type'],s['binding'],s['visibility'])for s in dyn if s['section'])).encode()).hexdigest(),
                'scope':'Native static census; neither execution coverage nor runtime call frequency.'}


def attribute64(report,elf_paths):
    indexes={};ranges={}
    for key,path in elf_paths.items():
        with Elf64(path)as e:
            functions=[s for s in e.symbols()if s['type']==2 and s['size']and s['section']<len(e.sections)]
            functions.sort(key=lambda s:s['address']);indexes[key]=([s['address']for s in functions],functions)
            ranges[key]=[(name,s[3],s[5])for name,s in zip(e.section_names,e.sections)if s[2]&4]
    lines=Path(report).read_text().splitlines();total=int(next(line.split(':')[1]for line in lines if line.startswith('Event count:')))
    rows=[];sums=Counter();by_dso=Counter()
    for line in lines:
        m=re.fullmatch(r'\s*(\d+)\s+(\S+)\s+(.+?)\s*',line)
        if not m:continue
        period=int(m[1]);dso=Path(m[2]).name;symbol=m[3];resolved=symbol;section=None
        n=re.search(r'\[\+([0-9a-fA-F]+)\]$',symbol)
        if n and dso in indexes:
            pc=int(n[1],16);starts,functions=indexes[dso];i=bisect.bisect_right(starts,pc)-1
            if i>=0 and pc<functions[i]['address']+functions[i]['size']:resolved=functions[i]['name']
            section=next((name for name,lo,size in ranges[dso]if lo<=pc<lo+size),None)
        category='TLS-resolver'if dso=='linker64'and'tlsdesc_resolver'in symbol else 'PLT-stub'if symbol=='@plt'or section=='.plt'else 'work-or-other-call-cost'
        rows.append({'period':period,'dso':dso,'symbol':symbol,'resolved':resolved,'category':category})
        sums[(dso,category)]+=period;by_dso[dso]+=period
    if sum(r['period']for r in rows)!=total:raise ValueError('profile leaf periods do not sum to Event count')
    grouped=Counter()
    for r in rows:grouped[(r['dso'],r['resolved'])]+=r['period']
    return {'report':str(report),'total_period':total,'all_periods_accounted':True,
            'dso_percent':{d:100*p/total for d,p in by_dso.most_common()},
            'categories':[{'dso':d,'category':c,'period':p,'percent':100*p/total}for(d,c),p in sums.most_common()],
            'top_resolved_leafs':[{'dso':d,'symbol':s,'period':p,'percent':100*p/total}for(d,s),p in grouped.most_common(40)],
            'limits':['Leaf PCs cannot attribute the TLS resolver to its caller/module.',
                      'PLT leaf share excludes caller BL instructions, target entry work and branch-prediction stalls; it is not total cross-DSO overhead.',
                      'Unresolved in-range PCs are coalesced by sized native symbols; not by nearest-name guesses.']}


def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--elf',action='append',type=Path,default=[]);p.add_argument('--profile',type=Path);p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    result={'elf':[census64(path)for path in a.elf]}
    if a.profile:result['profile']=attribute64(a.profile,{path.name.replace('-unstripped',''):path for path in a.elf})
    a.output.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({'output':str(a.output),'elf':len(a.elf),'profile':bool(a.profile)}))


if __name__=='__main__':main()
