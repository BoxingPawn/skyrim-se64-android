"""Loop-level hoisting of epoch-window validation (CODEGEN11, opt-in --region-hoist).

Derived-source planner used by region_sites64.module64(..., hoist=True).

Model (all decisions are textual and conservative; any doubt = site stays on the
codegen9 per-access window / exact path):

* A loop is an INNERMOST backward-goto range [header, last block] whose text only
  uses a vetted vocabulary (no calls, returns, indirect dispatch, unknown helpers).
* A memory site is a candidate when its address is `consts + sum(se_reg(c,i,64,0)*k)`
  and no write to any of those registers can happen textually before the site inside
  the loop. Edges inside the loop are forward-only except back edges to the header,
  so the register values at the loop header equal the values at the site.
* Candidates sharing the same register terms are clustered (span <= SPAN bytes) into
  a group. At the header of EVERY iteration the group range is validated once
  (se_lh_arm64: epoch window or exact non-faulting lookup, ungated/unshared/no observer)
  and sites inside use `ptr + constant offset` while the group is armed. If the arm
  fails the sites run the unchanged codegen9 path, so faults happen at the same
  instruction with the same state (never an early fault).
* Armed state is cleared on every edge leaving the loop, so entering a loop in the
  middle (switch dispatch) can never use a stale pointer.
* Epoch changes by another guest thread inside one iteration are noticed at the next
  header (documented one-iteration latency; own-thread map changes need calls, which
  make a loop ineligible).
All inserted text is wrapped in /*se_lh*/ ... /*se_lh_end*/ markers (revert removes it).
"""
import re
from bisect import bisect_right
from cached_tls64 import code_tokens

MARK_A='/*se_lh*/'
MARK_B='/*se_lh_end*/'
MARKED=re.compile(re.escape(MARK_A)+r'.*?'+re.escape(MARK_B),re.S)
SPAN=2048
MAX_GROUPS=8
GROUP='se_lh_p64'
WINS='se_lh_w64'
HOIST_FAMILIES={'se_load':False,'se_store':True,'se_vload':False,'se_vstore':True}

# Calls that cannot write a guest GPR, change the memory map, or leave the function.
ALLOWED_CALLS=frozenset('''UINT64_C INT64_C UINT32_C memcpy memset if for while sizeof
se_reg se_put se_cond se_add se_sub se_logic se_incdec se_carry se_shift se_rotate se_sext
se_lane se_setlane se_fp_scalar se_comisd se_comiss se_ucomiss se_minmaxss se_divss
se_load se_store se_vload se_vstore se_atomic se_atomic_delta32 se_pause se_fence
se_step se_step_block_fast64 se_step_preaccounted64 se_block_slow_boundary64
se_block_observer_enabled64 se_instruction_observe64 se_register_span_ready64
se_register_span_alu64
se_cached_tls_se_instruction_observe64 se_cached_tls_se_load se_cached_tls_se_store
se_cached_tls_se_vload se_cached_tls_se_vstore se_cached_tls_se_atomic
se_cached_tls_se_atomic_delta32'''.split())
DENY_WORDS=frozenset(('switch',))
KEYWORDS=frozenset(('if','for','while','return','sizeof','goto','else','do','case','default'))


def blank_preprocessor(text):
    """Same-length copy with preprocessor lines blanked (offsets preserved)."""
    return re.sub(r'(?m)^[ \t]*#[^\n]*',lambda m:' '*len(m.group()),text)


def split_args(source,tokens,index):
    """Top-level argument spans (absolute) of the call whose name token is tokens[index]."""
    spans=[];start=tokens[index+1].end();depth=0
    for at in range(index+2,len(tokens)):
        word=tokens[at].group()
        if word==')'and not depth:
            spans.append((start,tokens[at].start()));return spans,tokens[at].end()
        if word==','and not depth:
            spans.append((start,tokens[at].start()));start=tokens[at].end();continue
        if word in '([{':depth+=1
        elif word in ')]}':depth-=1
    raise ValueError('unterminated call')


def parse_address(text):
    """((reg,scale),...), signed displacement  or None."""
    text=text.strip()
    if not(text.startswith('(')and text.endswith(')')):return None
    inner=text[1:-1];terms=[];depth=0;cur=''
    for ch in inner:
        if ch=='('  :depth+=1
        elif ch==')':depth-=1
        if ch=='+'and not depth:terms.append(cur);cur=''
        else:cur+=ch
    terms.append(cur)
    regs=[];disp=0
    for term in terms:
        term=term.strip()
        m=re.fullmatch(r'UINT64_C\(0x([0-9a-fA-F]+)\)',term)
        if m:disp=(disp+int(m[1],16))&((1<<64)-1);continue
        m=re.fullmatch(r'\(se_reg\(c,(\d+),64,0\)\*([1248])\)',term)
        if m and int(m[1])<16:regs.append((int(m[1]),int(m[2])));continue
        return None
    if disp>=1<<63:disp-=1<<64
    return tuple(sorted(regs)),disp


def match_paren(text,open_at):
    depth=0
    for i in range(open_at,len(text)):
        ch=text[i]
        if ch=='(':depth+=1
        elif ch==')':
            depth-=1
            if not depth:return i+1
    raise ValueError('unbalanced parenthesis')


def reg_write_events(text,lo,hi,ranges_to_skip):
    """[(position, register-or-None for ALL)] for GPR writes in text[lo:hi].

    `se_put(c,N,...)` writes at the end of the call; `c->r[N]` is a write only when
    assigned / incremented / address-taken. Occurrences inside memory-site call
    ranges are reads of the address expression and are skipped. Unknown index = ALL.
    """
    clean=blank_preprocessor(text[lo:hi]);events=[]
    skip=lambda p:any(a<=p<b for a,b in ranges_to_skip)
    for m in re.finditer(r'\bse_put\s*\(\s*c\s*,\s*(\w+)\s*,',clean):
        end=match_paren(clean,clean.index('(',m.start()))
        events.append((lo+end,int(m[1])if m[1].isdigit()else None))
    for m in re.finditer(r'\bc\s*->\s*r\s*\[\s*(\w+)\s*\]',clean):
        pos=lo+m.start()
        if skip(pos):continue
        reg=int(m[1])if m[1].isdigit()else None
        after=clean[m.end():m.end()+4].lstrip()
        before=clean[max(0,m.start()-3):m.start()].rstrip()
        write=bool(re.match(r'(?:[-+*/%&|^]|<<|>>)?=(?!=)|\+\+|--',after))or before.endswith(('&','++','--'))
        if before.endswith('&'):events.append((pos,None))        # address taken: may alias any GPR
        elif write or reg is None:events.append((pos,reg))
    # any other mention of the register array (pointer arithmetic, memcpy, ...) is unknown
    for m in re.finditer(r'\bc\s*->\s*r\b(?!\s*\[)',clean):
        events.append((lo+m.start(),None))
    return events


def plan64(source,tokens,calls,start,end,*,site_slots,min_sites=2,max_groups=MAX_GROUPS,persist=False):
    """Plan hoisting for one function text source[start:end].

    calls: [(name_token, args_insert_position, family, slot_group, token_index)] in order.
    Returns None or dict(edits=[...], call_extra={call_index:(group,offset)},
    declaration=str, stats=dict).
    """
    part=source[start:end];clean=blank_preprocessor(part)
    labels=[(m.start()+start,int(m[1],16))for m in re.finditer(r'(?m)^L_([0-9a-f]+):',clean)]
    if not labels:return None
    first_label=labels[0][0]
    lpos=[p for p,_ in labels];lval=[v for _,v in labels]
    def block_of(pos):
        k=bisect_right(lpos,pos)-1
        return k if k>=0 else None
    index_of={v:k for k,v in enumerate(lval)}
    # backward gotos
    ranges={}
    gotos=[]
    for m in re.finditer(r'goto L_([0-9a-f]+);',clean):
        pos=m.start()+start
        if pos<first_label:continue
        target=int(m[1],16);b=block_of(pos)
        gotos.append((pos,m.end()+start,target,b))
        if b is None or target not in index_of:continue
        if target<=lval[b]:
            h=index_of[target];ranges[h]=max(ranges.get(h,h),b)
    if not ranges:return None
    items=sorted(ranges.items())
    # innermost, properly nested/disjoint only
    chosen=[]
    for h,b in items:
        contains_other=any((h2,b2)!=(h,b) and h<=h2 and b2<=b for h2,b2 in items)
        partial=any((h2,b2)!=(h,b) and ((h<h2<=b<b2)or(h2<h<=b2<b)) for h2,b2 in items)
        if not contains_other and not partial:chosen.append((h,b))
    block_end=lambda k:lpos[k+1] if k+1<len(lpos) else end
    edits=[];call_extra={};decl_groups=0;arm_by_loop={};stats={'loops':0,'groups':0,'sites':0,'rejected_loops':0}
    all_sites=[]
    for (h,b) in chosen:
        lo,hi=lpos[h],block_end(b)
        # vocabulary
        ok=True
        ltoks=code_tokens(clean[lo-start:hi-start])
        for i,m in enumerate(ltoks):
            word=m.group()
            if word in DENY_WORDS:ok=False;why=word;break
            if i+1<len(ltoks)and ltoks[i+1].group()=='(' and re.match(r'[A-Za-z_]',word)and word not in KEYWORDS:
                if word.replace('se_cached_tls_','',1) not in ALLOWED_CALLS:ok=False;why=word;break
        if not ok:
            stats['rejected_loops']+=1
            rw=stats.setdefault('reject_words',{});rw[why]=rw.get(why,0)+1
            continue
        loop_calls=[(ci,c)for ci,c in enumerate(calls)if lo<=c[0].start()<hi]
        if not loop_calls:continue
        site_ranges=[]
        parsed=[]
        for ci,c in loop_calls:
            spans,close=split_args(source,tokens,c[4])
            site_ranges.append((c[0].start(),close))
            parsed.append((ci,c,spans,close))
        events=reg_write_events(source,lo,hi,site_ranges)
        all_events=sorted(events,key=lambda e:e[0])
        sites=[]
        for ci,c,spans,close in parsed:
            name=c[2]
            if name not in HOIST_FAMILIES or len(spans)<4:continue
            addr=parse_address(source[spans[2][0]:spans[2][1]])
            nsrc=source[spans[-1][0]:spans[-1][1]].strip()
            if addr is None or not nsrc.isdigit():continue
            n=int(nsrc)
            if not 1<=n<=16:continue
            regs,disp=addr
            pos=c[0].start()
            bad=any(p<pos and(r is None or r in{x for x,_ in regs})for p,r in all_events)
            if bad:continue
            sites.append(dict(ci=ci,name=name,regs=regs,d=disp,n=n,write=HOIST_FAMILIES[name]))
        by_key={}
        for s in sites:by_key.setdefault(s['regs'],[]).append(s)
        clusters=[]
        for key,lst in by_key.items():
            lst.sort(key=lambda s:s['d']);cur=[]
            for s in lst:
                if cur and s['d']+s['n']-cur[0]['d']>SPAN:clusters.append((key,cur));cur=[]
                cur.append(s)
            if cur:clusters.append((key,cur))
        clusters=[c for c in clusters if len(c[1])>=min_sites]
        clusters.sort(key=lambda c:-len(c[1]));clusters=clusters[:max_groups]
        if not clusters:continue
        arms=[];base=decl_groups
        for j,(key,lst) in enumerate(clusters):
            g=base+j;dmin=min(s['d']for s in lst);top=max(s['d']+s['n']for s in lst)
            wr=int(any(s['write']for s in lst))
            terms=[f'UINT64_C(0x{dmin&((1<<64)-1):x})']+[f'(se_reg(c,{r},64,0)*{k})'for r,k in key]
            arms.append(f'{GROUP}[{g}]=se_lh_arm64(&se_body_tls_local64,&{WINS}[{g}],c,({"+".join(terms)}),{top-dmin},{wr});')
            for s in lst:call_extra[s['ci']]=(g,s['d']-dmin)
            stats['sites']+=len(lst)
        decl_groups+=len(clusters);stats['groups']+=len(clusters);stats['loops']+=1
        # header arm: insert right after the label colon
        label_end=lo+len(f'L_{lval[h]:x}:')
        edits.append((label_end,label_end,MARK_A+''.join(arms)+MARK_B))
        clears=''.join(f'{GROUP}[{base+j}]=NULL;'for j in range(len(clusters)))
        # exit edges: any goto leaving [h,b] from a block inside the loop
        for pos,pend,target,gb in gotos:
            if gb is None or not(h<=gb<=b):continue
            inside=target in index_of and h<=index_of[target]<=b
            if inside:continue
            edits.append((pos,pos,MARK_A+'{'+clears+MARK_B))
            edits.append((pend,pend,MARK_A+'}'+MARK_B))
    if not decl_groups:return dict(edits=[],call_extra={},declaration='',stats=stats,groups=0)
    if persist:   # hoist windows live right behind the site windows of the same persistent slot block
        decl=MARK_A+f'SeRegionWin64*{WINS}=se_region_sites_local64+{site_slots};uint8_t*{GROUP}[{decl_groups}];memset({GROUP},0,sizeof {GROUP});'+MARK_B
    else:
        decl=MARK_A+f'SeRegionWin64 {WINS}[{decl_groups}];uint8_t*{GROUP}[{decl_groups}];memset({WINS},0,sizeof {WINS});memset({GROUP},0,sizeof {GROUP});'+MARK_B
    return dict(edits=edits,call_extra=call_extra,declaration=decl,stats=stats,groups=decl_groups)
