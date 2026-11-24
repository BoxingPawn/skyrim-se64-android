import re,sys,glob
def stat(path):
    txt=open(path).read()
    # function body: from 'int se_f_' to first line == '}'
    lines=txt.splitlines()
    i=next(k for k,l in enumerate(lines) if l.startswith('int se_f_'))
    body=[]
    for l in lines[i+1:]:
        body.append(l)
    # blocks: label -> text
    blocks={}; order=[]; cur=None
    for l in body:
        m=re.match(r'^L_([0-9a-f]+):$',l)
        if m:
            cur=int(m.group(1),16); blocks[cur]=[]; order.append(cur); continue
        if cur is not None: blocks[cur].append(l)
    pcs=set(blocks); enter=set()
    for pc,txt in blocks.items():
        if any('se_play_enter64' in x for x in txt): enter.add(pc)
    succ={}; preds={pc:set() for pc in order}
    for idx,pc in enumerate(order):
        t='\n'.join(blocks[pc]); s=set()
        for m in re.finditer(r'goto L_([0-9a-f]+);', t): s.add(int(m.group(1),16))
        # fall-through: terminal plain goto to next instruction?
        last=[x for x in blocks[pc] if x.strip()]
        if last and re.match(r'^goto L_([0-9a-f]+);$', last[-1].strip()):
            s.add(int(re.match(r'^goto L_([0-9a-f]+);$', last[-1].strip()).group(1),16))
        succ[pc]=s
    for pc,s in succ.items():
        for t in s:
            if t in preds: preds[t].add(pc)
    # chains over blocks that have an enter
    chainlen={}; n=0; heads={}
    visited=set()
    for pc in order:
        if pc in enter and pc not in visited:
            cur=pc; L=1; visited.add(pc)
            while True:
                nxt=succ[cur]
                ok=None
                if len(nxt)==1:
                    t=next(iter(nxt))
                    if t in enter and preds.get(t)=={cur} and t not in visited:
                        ok=t
                if ok is None: break
                visited.add(ok); L+=1; cur=ok
            chainlen[pc]=L
    tot=len(enter); chained=sum(chainlen.values())
    print('%-40s blocks=%4d enter_blocks=%3d chains=%3d chained_blocks=%3d (%.0f%% of enters) max_chain=%d'%(
        path.split('/')[-1][:40],len(order),tot,len(chainlen),chained,100*chained/max(tot,1),max(chainlen.values() or [1])))
    return tot,chained
T=C=0
for f in sorted(glob.glob('priv/ve/body_*.c')):
    t,c=stat(f); T+=t; C+=c
print('TOTAL enter_blocks',T,'chained',C,'%.0f%%'%(100*C/max(T,1)))
