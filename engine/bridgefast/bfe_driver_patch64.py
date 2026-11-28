#!/usr/bin/env python3
"""R21 se64-bridgefast bfe: O(1) skip of the 64-entry child_observed_mappings scan on the turn-free Unmap routes.
Usage: bfe_driver_patch64.py <in.c> <out.c>  (applied after ptrfast2 gatefirst + bridgediet5 brpush).

Problem: every served turn-free Unmap (lean route se64_bridge_tf_route_cls3_64 and the admit route; ~8.9k/frame on
the Odin) runs child_observed_find(tf_resource): a 64-iteration scan of a 24-byte-stride table (6 ARM instructions per
iteration = 384 instructions + 24 cache lines per Unmap) that in steady state finds nothing - entries are only created
by the turn-bound child_d3d11_call Map path (diagnostic observed mapping), the turn-free Map fast path never creates one.
Fix: child_observed_live64 = exact number of entries with resource != 0, maintained at EVERY mutation site (1 insert,
5 clears; the insert fills an entry found by find(0), i.e. empty; a clear decrements only if the entry was non-empty,
and stores resource=0 BEFORE the decrement so live >= the number of non-empty entries at every instant). With the
switch on (run-dir file se64.bfe or SE64_BRIDGE_BFE=1, re-polled every 2^18 uses per thread) the two tf-route sites
skip the scan when live == 0: find(x) for x != 0 (both sites test tf_resource != 0 first) returns -1 exactly when no
entry holds x, and live == 0 means no entry holds any non-zero value. The counter is maintained regardless of the
switch (relaxed atomics; the tf reads run under bridge_lock like the original scan; the only clear outside
bridge_lock is the SE64_CAPTURE_INITIAL_TEXTURES diagnostic, whose existing unlocked clear already raced the scan).
Guest-visible state is untouched (the table is driver-private diagnostics)."""
import sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
fdef = 'static int child_observed_find(uint64_t resource){for(unsigned k=0;k<SE_D3D11_GUEST_MAP_WINDOWS;++k)if(child_observed_mappings[k].resource==resource)return (int)k;return -1;}\n'
assert s.count(fdef) == 1, ('find def', s.count(fdef))
helpers = fdef + r'''/* R21 se64-bridgefast bfe (bridgefast/bfe_driver_patch64.py): exact live count + switch */
static unsigned child_observed_live64;
static inline void child_observed_clear_bf64(int om){const uint64_t was=child_observed_mappings[om].resource;child_observed_mappings[om].resource=0;if(was)__atomic_fetch_sub(&child_observed_live64,1u,__ATOMIC_RELAXED);}
static int se64_bfe_state64=-1;static __thread unsigned se64_bfe_poll64;
static int se64_bfe_probe64(void){
 const char*e=getenv("SE64_BRIDGE_BFE");if(e&&e[0]=='1'&&!e[1])return 1;
 static const char*const names[2]={"SE64_LIVECTL_FILE","SE64_LIVECTL_FILE_ALT"};
 for(unsigned i=0;i<2;++i){const char*p=getenv(names[i]);size_t n=p?strlen(p):0;
  if(n<8||n>480||strcmp(p+n-8,"se64.ctl"))continue;char path[512];memcpy(path,p,n-8);memcpy(path+n-8,"se64.bfe",9);if(!access(path,R_OK))return 1;}
 return 0;
}
__attribute__((noinline,cold)) static int se64_bfe_repoll64(int v){
 const int n=se64_bfe_probe64();
 if(n!=v){__atomic_store_n(&se64_bfe_state64,n,__ATOMIC_RELAXED);fprintf(stderr,"nt64 control bfe=%d (1 observed-scan skip on tf Unmap, 0 full scan) live=%u\n",n,__atomic_load_n(&child_observed_live64,__ATOMIC_RELAXED));}
 return n;
}
static inline __attribute__((always_inline)) int se64_bfe_on64(void){
 const int v=__atomic_load_n(&se64_bfe_state64,__ATOMIC_RELAXED);
 if(__builtin_expect(v<0||!(++se64_bfe_poll64&((1u<<18)-1u)),0))return se64_bfe_repoll64(v);
 return v;
}
static inline __attribute__((always_inline)) int child_observed_find_tf64(uint64_t resource){ /* resource != 0 at both call sites */
 if(__builtin_expect(se64_bfe_on64()>0,1)&&!__atomic_load_n(&child_observed_live64,__ATOMIC_RELAXED))return -1;
 return child_observed_find(resource);
}
'''
s = s.replace(fdef, helpers)
ins = 'child_observed_mappings[om].resource=args[1];'
assert s.count(ins) == 1, ('insert', s.count(ins))
s = s.replace(ins, ins + 'if(args[1])__atomic_fetch_add(&child_observed_live64,1u,__ATOMIC_RELAXED);')
clr = 'if(om>=0){child_observed_mappings[om].resource=0;'
assert s.count(clr) == 5, ('clears', s.count(clr))
s = s.replace(clr, 'if(om>=0){child_observed_clear_bf64(om);')
# every remaining write of .resource must be one of the two patched forms
import re
writes = re.findall(r'child_observed_mappings\[[^\]]+\]\.resource=(?!=)', s)
assert len(writes) == 2, ('resource writes', writes)  # insert + inside clear_bf64
use = 'int om=child_observed_find(tf_resource);'
assert s.count(use) == 2, ('tf uses', s.count(use))
s = s.replace(use, 'int om=child_observed_find_tf64(tf_resource); /* bfe */')
open(dst, 'w').write(s)
print('bridgefast bfe driver patch applied')
