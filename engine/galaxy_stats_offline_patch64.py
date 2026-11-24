#!/usr/bin/env python3
"""galaxyfix: route the Galaxy Stats() import (thunk 0x7001001040) to the offline
IStats object of galaxy_accessors64.h (default ON). Fail-closed text patch of a
generated driver text: exactly one Stats import body and one glue anchor.
usage: galaxy_stats_offline_patch64.py <in.c> <out.c>"""
import sys
OLD = 'return se_galaxy_accessor_import64(c,&native_galaxy_unavailable,SE_GALAXY64_STATS);}'
NEW = 'return child_galaxy_stats_offline(c);}'
ANCHOR = 'static unsigned child_galaxy_uninitialized_ticks;\n'
GLUE = r'''/* galaxyfix: offline IStats object (galaxy_accessors64.h). Before dispatch is armed
 * (strict prefix) the NULL accessor is unchanged. After it, the read-only page is
 * mapped once into the shared process space under the held turn (same law as
 * child_redist_jump's lazy image mapping) and Stats() returns the object. */
static uint8_t child_galaxy_stats_page[SE_GALAXY_STATS_OFFLINE_BYTES] __attribute__((aligned(4096)));
static int child_galaxy_stats_mapped;static uint64_t child_galaxy_stats_calls;
static int child_galaxy_stats_offline(SeCpu*c){
 if(c->error)return c->error;
 if(!child_dispatch_armed)return se_galaxy_accessor_import64(c,&native_galaxy_unavailable,SE_GALAXY64_STATS);
 SeExecutionTurn*turn=c->execution_context;
 if(!turn||!turn->held||turn->space!=main_guest_turn.space){fprintf(stderr,"galaxy_stats_offline refused turn=%p\n",(void*)turn);return c->error=SE_TARGET;}
 if(!child_galaxy_stats_mapped){
  se_galaxy_stats_offline_build64(child_galaxy_stats_page,SE_GALAXY_STATS_OFFLINE_BASE);
  SeHeap*h=turn->space;
  if(se_heap_map(c,h,SE_GALAXY_STATS_OFFLINE_BASE,SE_GALAXY_STATS_OFFLINE_BYTES,child_galaxy_stats_page,0)){fprintf(stderr,"galaxy_stats_offline map_failed\n");return c->error?c->error:(c->error=SE_TARGET);}
  pthread_rwlock_wrlock(&h->regions_gate);h->regions[h->count-1].writable=0;se_regions_unlock64(&h->regions_gate);se_execution_refresh(c,turn);
  child_galaxy_stats_mapped=1;
  fprintf(stderr,"galaxy_stats_offline mapped base=0x%llx slots=%u readonly=1\n",(unsigned long long)SE_GALAXY_STATS_OFFLINE_BASE,SE_GALAXY_ISTATS_SLOTS);
 }
 int rc=se_galaxy_stats_offline_import64(c,&native_galaxy_unavailable,SE_GALAXY_STATS_OFFLINE_BASE);
 if(!rc&&++child_galaxy_stats_calls<=16)fprintf(stderr,"galaxy_stats_offline call=%llu object=0x%llx\n",(unsigned long long)child_galaxy_stats_calls,(unsigned long long)SE_GALAXY_STATS_OFFLINE_BASE);
 return rc;
}
'''
def patch(text):
    for k, n in ((OLD, 1), (ANCHOR, 1), ('child_galaxy_stats_offline', 0), ('#include "galaxy_accessors64.h"', 1)):
        if text.count(k) != n:
            raise SystemExit('galaxy_stats_offline_patch64: anchor count %d != %d: %r' % (text.count(k), n, k[:60]))
    # glue must come after child_dispatch_armed/main_guest_turn/native_galaxy_unavailable
    for k in ('static int child_dispatch_armed;', 'static SeGalaxyUnavailable64 native_galaxy_unavailable;'):
        if not (0 <= text.find(k) < text.find(ANCHOR)):
            raise SystemExit('galaxy_stats_offline_patch64: %r not before glue anchor' % k)
    text = text.replace(ANCHOR, GLUE + ANCHOR, 1)
    return text.replace(OLD, NEW, 1)
if __name__ == '__main__':
    src = open(sys.argv[1]).read()
    open(sys.argv[2], 'w').write(patch(src))
    print('galaxy_stats_offline_patch64: OK')
