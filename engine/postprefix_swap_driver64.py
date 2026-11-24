"""Pure driver transformer for the opt-in post-prefix bundle switch (never writes files)."""
import re

TABLE_HEADER = 'postprefix-swap-roots.h'
HOOK = r'''
 /* postprefix swap: strictly after the strict prefix was serialized (same guard as the cached refresh) */
 if(child_dispatch_armed&&child_after_strict_prefix){
  int postswap_status=0;
  if(se_postswap_try64(&se_postswap_state64,&se_postswap_handle64,c,target,"RUNTIME",se_postswap_table64,SE_POSTSWAP_COUNT64,&postswap_status))return postswap_status;
 }
'''


def patch_postprefix_swap64(driver, runtime_sha):
    """Insert the guarded hook directly before the single static switch and its includes."""
    if not re.fullmatch('[0-9a-f]{64}', runtime_sha):
        raise ValueError('runtime SHA256 pin')
    anchor = 'switch(target){'
    if driver.count(anchor) != 1:
        raise ValueError('unique dispatch switch anchor required')
    include_anchor = '#include "guest_threads.h"'
    if driver.count(include_anchor) != 1:
        raise ValueError('unique include anchor required')
    if 'se_postswap_try64' in driver:
        raise ValueError('post-prefix swap already applied')
    driver = driver.replace(include_anchor, include_anchor + '\n#include "body_bundle64.h"\n#include "postprefix_swap64.h"\n#include "' + TABLE_HEADER + '"', 1)
    return driver.replace(anchor, HOOK.replace('RUNTIME', runtime_sha) + anchor, 1)
