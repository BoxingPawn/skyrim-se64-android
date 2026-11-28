#!/usr/bin/env python3
"""Apply owner backing to a PRIVATE generated driver, with exact anchors.
No routing/guest instructions/registers or immutable prefix guards are changed.
The driver is built with SE64_MANAGED_BACKING64 and linked with the provider.
All original body sources can independently opt into compact managed accesses.
"""
import argparse,json,re,hashlib
from pathlib import Path
from prototype_directmem64 import replace_once

HW_REPORT64 = r'''static void se_hw_report64(void){
    SeHwStats64 st;se_hw_stats64(&st);
    {const char*au=getenv("SE64_HWMEM_AUDIT");if(au&&!strcmp(au,"1")){uint64_t first=0;long bad=se_hw_audit_maps64(&first);fprintf(stderr,"hwmem64 audit_maps final bad_pages=%ld first=0x%llx\\n",bad,(unsigned long long)first);}}
    fprintf(stderr,"hwmem64 final armed=%d reason=%d validations=%llu arms=%llu disarms=%llu faults=%llu protect_calls=%llu eligible_slots=%llu marked_slots=%llu violators=%u kinds=0x%x last_bad=0x%llx/0x%llx\\n",st.armed,st.reason,(unsigned long long)st.validations,(unsigned long long)st.arms,(unsigned long long)st.disarms,(unsigned long long)st.faults,(unsigned long long)st.protect_calls,(unsigned long long)st.eligible_slots,(unsigned long long)st.marked_slots,st.violators,st.violation_kinds,(unsigned long long)st.bad_base,(unsigned long long)st.bad_size);
}
'''
HW_ARM64 = r'''
         {const char*hw=getenv("SE64_HWMEM");if(hw&&!strcmp(hw,"1")){
          const char*vf=getenv("SE64_HWMEM_VERIFY");if(vf&&!strcmp(vf,"1"))se_hw_set_verify64(1);
          int hw_rc=se_hw_arm64(heap.regions,&heap.count);atexit(se_hw_report64);
          {const char*au=getenv("SE64_HWMEM_AUDIT");if(au&&!strcmp(au,"1")){uint64_t first=0;long bad=se_hw_audit_maps64(&first);fprintf(stderr,"hwmem64 audit_maps at_arm bad_pages=%ld first=0x%llx\\n",bad,(unsigned long long)first);}}
          SeHwStats64 st;se_hw_stats64(&st);
          fprintf(stderr,"hwmem64 requested=1 rc=%d armed=%d reason=%d eligible_slots=%llu marked_slots=%llu violators=%u kinds=0x%x last_bad=0x%llx/0x%llx\\n",hw_rc,st.armed,st.reason,(unsigned long long)st.eligible_slots,(unsigned long long)st.marked_slots,st.violators,st.violation_kinds,(unsigned long long)st.bad_base,(unsigned long long)st.bad_size);}}'''

HW_DEFINE64 = b"#ifndef SE64_HWMEM64\n#define SE64_HWMEM64 1\n#endif\n"
HW_INLINE_DEFINE64 = b"#ifndef SE64_HWMEM_INLINE64\n#define SE64_HWMEM_INLINE64 1\n#endif\n"

def hwmem_mode64(args):
    """False (off), True (call-form wrappers) or 'inline' (asm-goto sites with a fault table)."""
    if getattr(args, 'hwmem_inline', False):
        return 'inline'
    return bool(getattr(args, 'hwmem', False))

def header_bytes64(root, hwmem=False):
    """Bytes of managed_identity64.h to stage for bodies. hwmem prepends the opt-in SE64_HWMEM64 define
    ('inline' also SE64_HWMEM_INLINE64); derived copy, so every cache identity changes with the mode."""
    data = (Path(root) / 'managed_identity64.h').read_bytes()
    if hwmem == 'inline':
        return HW_DEFINE64 + HW_INLINE_DEFINE64 + data
    return HW_DEFINE64 + data if hwmem else data

def driver64(text):
 if '#include "managed_identity64.h"' in text:raise ValueError('driver already configured')
 # R21 ptrfast2: never in front of the gatebr header - runtime.h (via managed_identity64.h) must be parsed
 # AFTER region_gates64.h's reader redirect, else driver se_ptr keeps the real bionic rwlock pair.
 gate=re.match(r'#include "region_gates64\.h"[^\n]*\n',text)
 text=(text[:gate.end()]+'#include "managed_identity64.h"\n'+text[gate.end():]) if gate else '#include "managed_identity64.h"\n'+text
 text=replace_once(text,'int main(int argc,char **argv){',HW_REPORT64+'int main(int argc,char **argv){')
 text=replace_once(text,'int main(int argc,char **argv){','''int main(int argc,char **argv){
    const char*identity_mode=getenv("SE64_MANAGED_IDENTITY");
    int identity_requested=identity_mode&&!strcmp(identity_mode,"1");
    int identity_faults=0;
    if(identity_requested&&!se_identity_fault_install64())identity_faults=1;
    int identity_rc=se_identity_start64(identity_faults,UINT64_C(0x4000000000));
    if(!se_identity_active64()&&identity_faults)se_identity_fault_remove64();
    fprintf(stderr,"managed_identity64 requested=%d active=%d startup_rc=%d native_page=%ld checked_fallback=%d\\n",identity_requested,se_identity_active64(),identity_rc,sysconf(_SC_PAGESIZE),!se_identity_active64());
''')
 old='uint8_t *bytes=malloc((size_t)size),stack[16384],teb[4096] ,tls_memory[16384] ,crt_memory[262144];'
 new='''uint8_t *bytes=se_identity_alloc64(IMAGE_BASE,(uint64_t)size,PROT_READ|PROT_WRITE);
    uint8_t *stack=mmap(NULL,16384,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    uint8_t *teb=se_identity_alloc64(UINT64_C(0x400000000),4096,PROT_READ|PROT_WRITE);
    uint8_t *tls_memory=se_identity_alloc64(UINT64_C(0x600000000),16384,PROT_READ|PROT_WRITE);
    uint8_t *crt_memory=se_identity_alloc64(UINT64_C(0x500000000),262144,PROT_READ|PROT_WRITE);
    if(bytes==MAP_FAILED||stack==MAP_FAILED||teb==MAP_FAILED||tls_memory==MAP_FAILED||crt_memory==MAP_FAILED)return 9;'''
 head,main=text.split('int main(int argc,char **argv){',1)
 main=replace_once(main,old,new)
 for name,n in [('stack',16384),('teb',4096),('tls_memory',16384),('crt_memory',262144)]:main=main.replace(f'sizeof({name})',str(n))
 main=main.replace('free(bytes);','if(se_identity_release64(bytes,(uint64_t)size))abort();')
 # The old --threads fixture has different stack/image ownership; leave it
 # explicitly unavailable only when identity backing is actually enabled.
 main=main.replace('if(argc==3){','if(argc==3&&se_identity_active64())return 9;\n    if(argc==3){',1)
 main=replace_once(main,'int rc=dispatch(&c,roots[fixture[0]]);','(void)se_identity_bind_cpu64(&c);int rc=dispatch(&c,roots[fixture[0]]);')
 text=head+'int main(int argc,char **argv){'+main
 # The anchor ends with the closing brace of the post-prefix arena block: the arming code must stay
 # INSIDE that block, so the brace is re-emitted after it (dropping it left the whole driver one brace
 # deep, which the current driver text exposes: 2026-11-10 chunk M2).
 text=replace_once(text,'regions=%zu\\n",heap.count);}','regions=%zu\\n",heap.count);'+HW_ARM64+'}')
 # Redist owner: readonly native pages mirror readonly guest descriptors.
 text=replace_once(text,'uint8_t*image=f?malloc(size):NULL;','uint8_t*image=f?se_identity_alloc64(base,size,PROT_READ|PROT_WRITE):NULL;if(image==MAP_FAILED)image=NULL;')
 text=text.replace('free(image);fprintf(stderr,"redist_', 'if(image&&se_identity_release64(image,size))abort();fprintf(stderr,"redist_')
 # The redist descriptor flip exists in two shapes: the pre-6c text and the viewlaw1 step-6c text that brackets it
 # with the regions_gate wrlock (d3dtf_driver_patch64.py). Exactly one must be present; the mprotect is prefixed.
 rd_old='h->regions[h->count-1].writable=0;se_execution_refresh(c,turn);child_redist_images[k]=image;'
 rd_new='pthread_rwlock_wrlock(&h->regions_gate);h->regions[h->count-1].writable=0;se_regions_unlock64(&h->regions_gate);se_execution_refresh(c,turn);child_redist_images[k]=image;'
 rd=rd_new if text.count(rd_new)==1 else rd_old
 text=replace_once(text,rd,'if(mprotect(image,(size_t)size,PROT_READ))abort();'+rd)
 # Fail closed on a derivation that does not produce syntactically balanced C (a dropped anchor brace is
 # exactly how the 2026-11-10 driver text broke the old transform).
 if text.count('{')!=text.count('}'):raise ValueError('derived driver brace balance broken (%d/%d)'%(text.count('{'),text.count('}')))
 return text

def module64(text,enabled=True):
 text=text.replace('#include "managed_identity64.h"\n','')
 # Reversible derived pass: restore ordinary spellings before reapplying.
 text=re.sub(r'\bse_managed_ctx_(load|store)64\(\s*&se_body_identity_local64\s*,\s*',lambda m:'se_'+m[1]+'(',text)
 text=re.sub(r'\bse_managed_load64\(', 'se_load(',text)
 text=re.sub(r'\bse_managed_store64\(', 'se_store(',text)
 text=re.sub(r'\nSeManagedAccess64 se_body_identity_local64=(?:se_managed_access_capture64\(\)|\(SeManagedAccess64\)\{se_body_tls_local64.shadow,se_body_tls_local64.hint,&se_identity_binding64\});\n', '',text)
 if not enabled:return text
 for name in ('load','store','scalar_load64','scalar_store64'):
  dest='store' if 'store' in name else 'load'
  text=re.sub(r'\bse_cached_tls_se_'+name+r'\(\s*&se_body_tls_local64\s*,\s*','se_managed_ctx_'+dest+'64(&se_body_identity_local64,',text)
 if re.search(r'\bse_cached_tls_se_(?:load|store|scalar_load64|scalar_store64)\(',text):raise ValueError('unrecognized cached scalar context')
 for name in ('load','store'):
  text=re.sub(r'\bse_(?:scalar_'+name+'64|'+name+r')\(', 'se_managed_ctx_'+name+'64(&se_body_identity_local64,',text)
 # Every original native function gets its own stack-owned context. A cell
 # address, never its value, crosses calls/callbacks; canonical CPU ABI stays.
 starts=list(re.finditer(r'(?m)^(?:static\s+)?int\s+\w+\(SeCpu\s*\*\s*c\)\s*\{',text))
 edits=[]
 for i,m in enumerate(starts):
  end=starts[i+1].start() if i+1<len(starts)else len(text);part=text[m.end():end]
  if 'se_managed_ctx_' not in part:continue
  cached=re.search(r'SeBodyTls64 se_body_tls_local64\s*=\s*se_body_tls_capture64\(\)\s*;',part)
  if cached:
   at=m.end()+cached.end();decl='\nSeManagedAccess64 se_body_identity_local64=(SeManagedAccess64){se_body_tls_local64.shadow,se_body_tls_local64.hint,&se_identity_binding64};\n'
  else:at=m.end();decl='\nSeManagedAccess64 se_body_identity_local64=se_managed_access_capture64();\n'
  edits.append((at,decl))
 if text.count('se_managed_ctx_load64(')+text.count('se_managed_ctx_store64(')and not edits:raise ValueError('unrecognized original function entry for managed context')
 for at,decl in reversed(edits):text=text[:at]+decl+text[at:]
 return '#include "managed_identity64.h"\n'+text

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('driver');p.add_argument('--output',required=True);a=p.parse_args()
 source=Path(a.driver);out=Path(a.output)
 if source.resolve()==out.resolve():raise ValueError('private output must differ from input')
 text=source.read_text();out.write_text(driver64(text));print(json.dumps({'input_sha256':hashlib.sha256(text.encode()).hexdigest(),'output_sha256':hashlib.sha256(out.read_bytes()).hexdigest(),'routing_unchanged':True}))
if __name__=='__main__':main()
