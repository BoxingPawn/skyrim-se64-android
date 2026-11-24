"""Reversible per-site checked descriptor indices in native function locals.

Memory instructions sharing a guest address-base register share an index.
Loops can also reuse a single site. Each function owns at most 256 slots.
The cache holds indices; its helper rereads all live lookup policy. Canonical
instruction text, runtime/SeCpu ABI and semantic manifest hashes are unchanged.
"""
import re
from cached_tls64 import (LOCAL, PREFIX, code_tokens, apply_edits,
                          runtime_helpers, replace_tokens, VECTOR_WIDE_PRELUDE)
from region_loops64 import MARKED, GROUP, plan64
WIN_TABLE_N=16384   # entries of the per-thread persistent window table (region_sites64.h)

FAMILIES=('se_load','se_store','se_vload','se_vstore','se_atomic','se_atomic_delta32')
FAST_NAMES=('se_load','se_store')
FAST_FRONT=r'''#ifndef SE64_REGION_FAST64
#error "region-fast front ends require -DSE64_REGION_FAST64=1"
#endif
/* SE64_REGION_FAST_LITE64 drops the per-hit region-table pointer compare. Sound only
 * when EVERY write of SeCpu.regions that can change what an address maps to bumps
 * the epoch (audit: docs/SE64-LOADPATH.md). Default (strict) keeps the compare, i.e.
 * exactly the old window hit conditions. */
#ifndef SE_REGION_FAST_HIT64
#define SE_REGION_FAST_HIT64() ((void)0)   /* contract hook: counts proven fast hits */
#endif
#ifdef SE64_REGION_FAST_LITE64
#define SE_REGION_FAST_TABLE64(c,w) 1
#else
#define SE_REGION_FAST_TABLE64(c,w) ((uintptr_t)(c)->regions==(w)->regions)
#endif
/* Fast window front end (opt-in). The epoch is compared first; every other window field is
 * written together with the epoch when the window is filled, so the usual one-store-per-slot
 * function-entry initialisation (and the generated body text) stays exactly the epoch profile's. A hit needs: same epoch, a naturally aligned
 * 1/2/4/8-byte access inside the window's 16-byte-rounded span, and the same
 * region table pointer. Anything else (miss, misalignment, read-only store,
 * verify mode, tail of a region) runs the exact out-of-line path unchanged. */
/* Exact (unchanged) path, instantiated once per width so the width folds exactly as in the inline epoch profile. */
#define SE_REGION_FAST_EXACT64(W) \
static __attribute__((noinline)) uint64_t se_region_site_se_load_exact##W(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a){ \
    return se_region_site_se_load_impl(t,w,c,a,W);} \
static __attribute__((noinline)) void se_region_site_se_store_exact##W(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,uint64_t v){ \
    se_region_site_se_store_impl(t,w,c,a,v,W);} \
static __attribute__((noinline)) uint64_t se_region_site_se_load_miss##W(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a){ \
    return se_region_site_se_load_missimpl(t,w,c,a,W);} \
static __attribute__((noinline)) void se_region_site_se_store_miss##W(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,uint64_t v){ \
    se_region_site_se_store_missimpl(t,w,c,a,v,W);}
SE_REGION_FAST_EXACT64(1) SE_REGION_FAST_EXACT64(2) SE_REGION_FAST_EXACT64(4) SE_REGION_FAST_EXACT64(8)
#undef SE_REGION_FAST_EXACT64
static __attribute__((noinline)) uint64_t se_region_site_se_load_exact(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,unsigned n){
    return se_region_site_se_load_impl(t,w,c,a,n);}
static __attribute__((noinline)) void se_region_site_se_store_exact(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,uint64_t v,unsigned n){
    se_region_site_se_store_impl(t,w,c,a,v,n);}
static inline __attribute__((always_inline)) uint64_t se_region_site_se_load(
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,unsigned n){
    if(__builtin_constant_p(n)&&(n==1||n==2||n==4||n==8)){
      if(__builtin_expect(w->epoch!=se_mem_epoch_load64(),0)){   /* cannot be a window hit: skip the repeated test */
        if(n==1)return se_region_site_se_load_miss1(t,w,c,a);
        if(n==2)return se_region_site_se_load_miss2(t,w,c,a);
        if(n==4)return se_region_site_se_load_miss4(t,w,c,a);
        return se_region_site_se_load_miss8(t,w,c,a);
      }
      {
        uint64_t off=a-w->base;
        if(__builtin_expect(((off&(n-1))==0)&(off<w->rspan)&SE_REGION_FAST_TABLE64(c,w),1)){
            const uint8_t*p=(const uint8_t*)(uintptr_t)(a+w->delta);
            SE_REGION_FAST_HIT64();
            if(n==1)return __atomic_load_n((const uint8_t*)p,SE_GUEST_LOAD_ORDER);
            if(n==2)return __atomic_load_n((const uint16_t*)(const void*)p,SE_GUEST_LOAD_ORDER);
            if(n==4)return __atomic_load_n((const uint32_t*)(const void*)p,SE_GUEST_LOAD_ORDER);
            return __atomic_load_n((const uint64_t*)(const void*)p,SE_GUEST_LOAD_ORDER);
        }
      }
    }
    if(__builtin_constant_p(n)){
        if(n==1)return se_region_site_se_load_exact1(t,w,c,a);
        if(n==2)return se_region_site_se_load_exact2(t,w,c,a);
        if(n==4)return se_region_site_se_load_exact4(t,w,c,a);
        if(n==8)return se_region_site_se_load_exact8(t,w,c,a);
    }
    return se_region_site_se_load_exact(t,w,c,a,n);
}
static inline __attribute__((always_inline)) void se_region_site_se_store(
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,uint64_t v,unsigned n){
    if(__builtin_constant_p(n)&&(n==1||n==2||n==4||n==8)){
      if(__builtin_expect(w->epoch!=se_mem_epoch_load64(),0)){
        if(n==1){se_region_site_se_store_miss1(t,w,c,a,v);return;}
        if(n==2){se_region_site_se_store_miss2(t,w,c,a,v);return;}
        if(n==4){se_region_site_se_store_miss4(t,w,c,a,v);return;}
        se_region_site_se_store_miss8(t,w,c,a,v);return;
      }
      {
        uint64_t off=a-w->base;
        if(__builtin_expect(((off&(n-1))==0)&(off<w->wspan)&SE_REGION_FAST_TABLE64(c,w),1)){
            uint8_t*p=(uint8_t*)(uintptr_t)(a+w->delta);
            SE_REGION_FAST_HIT64();
            if(n==1)__atomic_store_n((uint8_t*)p,(uint8_t)v,SE_GUEST_STORE_ORDER);
            else if(n==2)__atomic_store_n((uint16_t*)(void*)p,(uint16_t)v,SE_GUEST_STORE_ORDER);
            else if(n==4)__atomic_store_n((uint32_t*)(void*)p,(uint32_t)v,SE_GUEST_STORE_ORDER);
            else __atomic_store_n((uint64_t*)(void*)p,v,SE_GUEST_STORE_ORDER);
            return;
        }
      }
    }
    if(__builtin_constant_p(n)){
        if(n==1){se_region_site_se_store_exact1(t,w,c,a,v);return;}
        if(n==2){se_region_site_se_store_exact2(t,w,c,a,v);return;}
        if(n==4){se_region_site_se_store_exact4(t,w,c,a,v);return;}
        if(n==8){se_region_site_se_store_exact8(t,w,c,a,v);return;}
    }
    se_region_site_se_store_exact(t,w,c,a,v,n);
}'''
SITE='se_region_sites_local64'
DEST='se_region_site_'


def validate_options64(args):
    if getattr(args,'region_fast',False):setattr(args,'region_epoch',True)
    enabled=bool(getattr(args,'region_sites',False)) or bool(getattr(args,'region_epoch',False)) or bool(getattr(args,'region_hoist',False)) or bool(getattr(args,'region_persist',False))
    if getattr(args,'region_hoist',False) or getattr(args,'region_persist',False):setattr(args,'region_epoch',True)
    if getattr(args,'region_epoch',False):setattr(args,'region_sites',True)
    if enabled and not getattr(args,'cache_body_tls',False):
        raise ValueError('--region-sites requires --cache-body-tls')
    if enabled and any(getattr(args,n,False)for n in('managed_identity','scalar_memory')):
        raise ValueError('--region-sites does not combine with managed/scalar-memory profiles')
    return enabled


def header64(runtime,epoch=False,hoist=False,fast=False,vector_wide=False,epoch_ticket=False):
    """Derive access/atomic semantics from the authenticated runtime verbatim."""
    helpers,_=runtime_helpers(runtime,vector_wide=vector_wide)
    selected={h.name:h for h in helpers if h.name in FAMILIES}
    if set(selected)!=set(FAMILIES):raise ValueError('region-site access helper closure changed')
    out=['/* Derived from the captured runtime by region_sites64.py. */',
         '#ifndef SE64_REGION_SITE_ACCESS64_H','#define SE64_REGION_SITE_ACCESS64_H',
         '#include "region_sites64.h"',
         '#if defined(__x86_64__)', '#define SE_GUEST_LOAD_ORDER __ATOMIC_RELAXED',
         '#define SE_GUEST_STORE_ORDER __ATOMIC_RELAXED',
         '#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)',
         '#define SE_GUEST_LOAD_ORDER __ATOMIC_ACQUIRE',
         '#define SE_GUEST_STORE_ORDER __ATOMIC_RELEASE','#else',
         '#define SE_GUEST_LOAD_ORDER __ATOMIC_SEQ_CST',
         '#define SE_GUEST_STORE_ORDER __ATOMIC_SEQ_CST','#endif']
    if vector_wide:out.extend(VECTOR_WIDE_PRELUDE)
    if fast and not epoch:raise ValueError('--region-fast requires --region-epoch')
    def build(helper,name,dest,ptr):
        text=helper.source
        # This only changes native inlining and supplies the site/context.
        text=re.sub(r'^(?:SE_MEMORY_INLINE64|static inline)',
                    'static inline __attribute__((always_inline))',text,count=1)
        text=replace_tokens(text,{name:dest,'se_ptr':ptr})
        tokens=code_tokens(text);edits=[]
        for i,m in enumerate(tokens[:-1]):
            if m.group()not in(dest,ptr)or tokens[i+1].group()!='(':continue
            args=('SeBodyTls64*se_tls,uint64_t se_epoch,' if epoch_ticket else 'SeBodyTls64*se_tls,')+('SeRegionWin64*'if epoch else 'size_t*')+'se_site,'if m.group()==dest else ('se_tls,se_epoch,se_site,' if epoch_ticket else 'se_tls,se_site,')
            edits.append((tokens[i+1].end(),tokens[i+1].end(),args))
        return apply_edits(text,edits)
    for name in FAMILIES:
        helper=selected[name]
        # Fast profile: scalar load/store keep their exact body under *_impl (always inline) and, for an epoch
        # mismatch (cannot be a window hit), a *_missimpl copy that skips the already-failed window test.
        # FAST_FRONT instantiates both once per width out of line and serves proven window hits inline
        # under the call-site name.
        if fast and name in FAST_NAMES:variants=[(DEST+name+'_impl','se_region_site_ptr64'),(DEST+name+'_missimpl','se_region_site_ptr_miss64')]
        else:variants=[(DEST+name,'se_region_site_ptr64')]
        for dest,ptr in variants:
            text=build(helper,name,dest,ptr)
            for guard in helper.guards:out.extend(guard)
            out.append(text)
            out.extend('#endif'for _ in helper.guards)
    if fast:out.append(epoch_ticket_front64(FAST_FRONT) if epoch_ticket else FAST_FRONT)
    if hoist:
        if not epoch:raise ValueError('loop hoisting requires epoch windows')
        if fast:out.extend(['#ifdef SE64_REGION_FAST_LITE64',
            '#error "SE64_REGION_FAST_LITE64 (no per-hit region-table compare) is unsound with --region-hoist: the hoist contract swaps SeCpu.regions without an epoch bump; use strict --region-fast"',
            '#endif'])
        for name in('se_load','se_store','se_vload','se_vstore'):
            helper=selected[name];text=helper.source
            text=re.sub(r'^(?:SE_MEMORY_INLINE64|static inline)',
                        'static inline __attribute__((always_inline))',text,count=1)
            text=replace_tokens(text,{name:'se_lh_site_'+name,'se_ptr':'se_lh_site_ptr64'})
            tokens=code_tokens(text);edits=[]
            for i,m in enumerate(tokens[:-1]):
                if m.group()not in('se_lh_site_'+name,'se_lh_site_ptr64')or tokens[i+1].group()!='(':continue
                args=('SeBodyTls64*se_tls,SeRegionWin64*se_site,uint8_t*se_grp,size_t se_off,'
                      if m.group()=='se_lh_site_'+name else 'se_tls,se_site,se_grp,se_off,')
                edits.append((tokens[i+1].end(),tokens[i+1].end(),args))
            text=apply_edits(text,edits)
            for guard in helper.guards:out.extend(guard)
            out.append(text)
            out.extend('#endif'for _ in helper.guards)
    out+=['#undef SE_GUEST_LOAD_ORDER','#undef SE_GUEST_STORE_ORDER','#endif','']
    return '\n'.join(out)


EPOCH_TICKET_SITES64 = 2


def epoch_ticket_front64(text):
    """--epoch-hoist derived front end: the caller supplies the memory-map epoch value.

    Every derived site function takes one extra `uint64_t se_epoch` argument and the two
    inline fast front ends compare the window against it instead of loading the global
    epoch. The fill path keeps its own live epoch read (see epoch_hoist64.header64), so a
    window is always stored with a currently valid epoch.
    """
    if text.count('se_mem_epoch_load64()') != EPOCH_TICKET_SITES64:
        raise ValueError('epoch hoist: fast front end epoch reads changed; review the profile')
    text = text.replace('se_mem_epoch_load64()', 'se_epoch')
    # Every exact/miss/impl instantiation that takes the cached-TLS context also takes the
    # epoch value; the definitions come from the SE_REGION_FAST_EXACT64 macro.
    n_def = text.count('(SeBodyTls64*t,SeRegionWin64*w')
    if n_def < 2:
        raise ValueError('epoch hoist: exact/miss definition signature changed')
    text = text.replace('(SeBodyTls64*t,SeRegionWin64*w', '(SeBodyTls64*t,uint64_t se_epoch,SeRegionWin64*w')
    text, n_call = re.subn(r'\b(se_region_site_se_(?:load|store)(?:_impl|_missimpl|_exact|_miss)?\d*\(t),',
                           r'\1,se_epoch,', text)
    if n_call < 8:
        raise ValueError('epoch hoist: exact/miss call sites changed (%d)' % n_call)
    # An invalid ticket must never equal a window's epoch. Windows are filled with a live
    # epoch (>=1) and cleared to 0, so a sentinel above any reachable epoch - the counter
    # would need 2^63 bumps - is the only value that can never match.
    anchor = '#ifndef SE_REGION_FAST_HIT64\n'
    if text.count(anchor) != 1:
        raise ValueError('epoch hoist: fast front end hook anchor changed')
    text = text.replace(anchor,
        '#define SE_EPOCH_TICKET_NONE64 UINT64_C(0x8000000000000000)\n'
        '/* --epoch-hoist: se_epoch is supplied by the caller; the exact/miss instantiations\n'
        ' * keep their own live epoch read, so a fill always stores a currently valid epoch. */\n'
        + anchor)
    for ret, name in (('uint64_t', 'se_region_site_se_load'), ('void', 'se_region_site_se_store')):
        old = ret + ' ' + name + '(\n        SeBodyTls64*t,'
        if text.count(old) != 1:
            raise ValueError('epoch hoist: %s front end signature changed' % name)
        text = text.replace(old, ret + ' ' + name + '(\n        SeBodyTls64*t,uint64_t se_epoch,')
    return text


def _address_group64(tokens,index,source):
    """A grouping hint only: each hit still validates its complete address.

    Read the third cached-TLS call argument (context, CPU, address). Generated
    addresses put their base register before their optional index register.
    Unknown expressions get separate slots; this cannot invent a cache hit.
    """
    start=tokens[index+1].end();depth=0;args=[]
    for at in range(index+2,len(tokens)):
        token=tokens[at]
        word=token.group()
        if word==')'and not depth:
            args.append(source[start:token.start()]);break
        if word==','and not depth:
            args.append(source[start:token.start()]);start=token.end();continue
        if word in ('(','[','{'):depth+=1
        elif word in (')',']','}'):depth-=1
    if len(args)<3:raise ValueError('region-site memory argument list')
    address=args[2]
    match=re.search(r'\bse_reg\(\s*c\s*,\s*(\d+)\s*,',address)
    if not match:match=re.search(r'\bc\s*->\s*r\s*\[\s*(\d+)\s*\]',address)
    if match:return 'register:'+match[1]
    if 'c->gs_base'in address:return 'GS'
    # RIP-relative/absolute operands are emitted solely as constant arithmetic.
    if re.fullmatch(r'[\s()+*|&0-9a-fxUINT64_C-]+',address):return 'constant'
    return None


def module64(module, enabled=True, *, maximum=256, reuse_only=True, epoch=False, hoist=False, persist=False):
    """Apply after cached TLS; undo before unconfiguring cached TLS itself."""
    canonical=MARKED.sub('',module).replace('#include "region_site_access64.h"\n','')
    canonical=re.sub(r'\bse_lh_site_(\w+)\(\s*&'+LOCAL+r'\s*,\s*&'+SITE+r'\[\d+\]\s*,\s*'+GROUP+r'\[\d+\]\s*,\s*\d+\s*,\s*',lambda m:PREFIX+m[1]+'(&'+LOCAL+', ',canonical)
    canonical=re.sub(r'\nsize_t '+SITE+r'\[(\d+)\];\nfor\(size_t se_region_site_i64=0;se_region_site_i64<\1;\+\+se_region_site_i64\)'+SITE+r'\[se_region_site_i64\]=SIZE_MAX;\n','',canonical)
    canonical=re.sub(r'\nSeRegionWin64\*'+SITE+r'=se_win_slots64\(\d+,\d+\);\n','',canonical)
    canonical=re.sub(r'\nSeRegionWin64 '+SITE+r'\[(\d+)\];\nfor\(size_t se_region_site_i64=0;se_region_site_i64<\1;\+\+se_region_site_i64\)'+SITE+r'\[se_region_site_i64\]\.epoch=0;\n','',canonical)
    for name in FAMILIES:
        canonical=re.sub(r'\b'+DEST+name+r'\(\s*&'+LOCAL+r'\s*,\s*&'+SITE+r'\[\d+\]\s*,\s*',PREFIX+name+'(&'+LOCAL+', ',canonical)
    if not enabled:return canonical,{'sites':0,'slots':0,'functions':0,'excluded':{}}
    if SITE in canonical:raise ValueError('region-site local collision/unrecognized derived input')
    if '#include "managed_identity64.h"'in canonical or '#include "scalar_memory64.h"'in canonical:
        raise ValueError('region-sites does not combine with managed/scalar-memory profiles')
    tokens=code_tokens(canonical);edits=[];depth=0;opening=None;calls=[];sites=slots=functions=0;excluded={};start=0
    hoisted={'loops':0,'groups':0,'sites':0,'rejected_loops':0}
    eligible={PREFIX+n:n for n in FAMILIES}
    def finish(end):
        nonlocal sites,slots,functions
        if not calls:return
        part=canonical[start:end]
        # This is a selection/footprint heuristic, never a semantics proof.
        # Every hit is validated even if an indirect edge changes the loop.
        current=None;loop=False
        for line in part.splitlines():
            label=re.match(r'L_([0-9a-f]+):',line)
            if label:current=int(label[1],16)
            if current is not None and any(int(t,16)<=current for t in re.findall(r'goto L_([0-9a-f]+);',line)):loop=True
        groups={};indices=[]
        for j,(_,_,_,group,_i)in enumerate(calls):
            group=group if group is not None else 'unknown:'+str(j)
            indices.append(groups.setdefault(group,len(groups)))
        reason='too_many_slots'if len(groups)>maximum else 'no_reuse'if reuse_only and not persist and not loop and len(groups)==len(calls) else None
        if reason:excluded[reason]=excluded.get(reason,0)+1;return
        plan=plan64(canonical,tokens,calls,start,end,site_slots=len(groups),persist=persist) if(hoist and epoch)else None
        extra=plan['call_extra'] if plan else {}
        nhoist=plan['groups']if plan else 0
        if persist and epoch:
            fm=re.search(r'\bse_f_([0-9a-f]+)\s*\(',part[:part.index('{')])
            key=int(fm[1],16)if fm else (functions+1)*0x9e3779b1
            base=((key*0x9E3779B97F4A7C15)>>20)%(WIN_TABLE_N-len(groups)-nhoist)
            declaration=f'\nSeRegionWin64*{SITE}=se_win_slots64({base},{len(groups)+nhoist});'+(plan['declaration']if plan else '')+'\n'
        else:
            declaration=None
        declaration=declaration if declaration is not None else (f'\nSeRegionWin64 {SITE}[{len(groups)}];\n'
                     f'for(size_t se_region_site_i64=0;se_region_site_i64<{len(groups)};++se_region_site_i64){SITE}[se_region_site_i64].epoch=0;'+(plan['declaration']if plan else '')+'\n') if epoch else (
                     f'\nsize_t {SITE}[{len(groups)}];\n'
                     f'for(size_t se_region_site_i64=0;se_region_site_i64<{len(groups)};++se_region_site_i64){SITE}[se_region_site_i64]=SIZE_MAX;\n')
        edits.append((opening,opening,declaration))
        for j,(m,at,name,_,_i)in enumerate(calls):
            if j in extra:
                g,off=extra[j]
                edits.append((m.start(),m.end(),'se_lh_site_'+name))
                edits.append((at,at,'&'+SITE+f'[{indices[j]}], {GROUP}[{g}], {off}, '))
            else:
                edits.append((m.start(),m.end(),DEST+name))
                edits.append((at,at,'&'+SITE+f'[{indices[j]}], '))
        if plan:
            edits.extend(plan['edits'])
            for k in('loops','groups','sites'):hoisted[k]+=plan['stats'][k]
            hoisted['rejected_loops']+=plan['stats']['rejected_loops']
            for w,n in plan['stats'].get('reject_words',{}).items():hoisted.setdefault('reject_words',{})[w]=hoisted.setdefault('reject_words',{}).get(w,0)+n
        sites+=len(calls);slots+=len(groups);functions+=1
    for i,m in enumerate(tokens):
        word=m.group()
        if word=='{':
            if depth==0:opening=m.end();start=m.start();calls=[]
            depth+=1
        elif word=='}':
            depth-=1
            if depth==0:finish(m.end())
            if depth<0:raise ValueError('unbalanced body braces')
        elif word in eligible and i+4<len(tokens) and tokens[i+1].group()=='(' and depth:
            # cached_tls64 owns this exact first-argument spelling.
            if [x.group()for x in tokens[i+2:i+5]]!=['&',LOCAL,',']:
                raise ValueError('region-site cached TLS context argument changed')
            calls.append((m,tokens[i+4].end(),eligible[word],_address_group64(tokens,i,canonical),i))
    if depth:raise ValueError('unbalanced body braces')
    result=apply_edits(canonical,edits)
    if sites:
        includes=list(re.finditer(r'(?m)^#include [^\n]*\n',result))
        if not includes:raise ValueError('region-site includes missing')
        at=includes[-1].end();result=result[:at]+'#include "region_site_access64.h"\n'+result[at:]
    return result,{'sites':sites,'slots':slots,'functions':functions,'excluded':excluded,'hoist':hoisted}
