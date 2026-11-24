"""Post-prefix clipboard and unavailable Galaxy routes in the generated driver.

Applied by prepare_pool_probe.py AFTER EH and legacy transformations for main
continuation. Stage IMPORTCENSUS_HEADERS alongside the driver. Prefix Global
routes remain verbatim. Galaxy accessors use the existing unavailable backend.
"""
import re

IMPORTCENSUS_HEADERS = ('global_moveable64.h', 'clipboard_text64.h', 'galaxy_accessors64.h')

WRAPPERS = r'''
static SeGlobalMemory64 child_global_memory64;
static SeClipboardText64 child_text_clipboard64;
static int child_importcensus_ready64;
static int child_importcensus_init64(SeCpu*c){
 if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 SeExecutionTurn*turn=c->execution_context;
 if(!child_after_strict_prefix||!child_dispatch_armed||!turn||!turn->held||!main_guest_turn.space)return c->error=SE_TARGET;
 if(!child_importcensus_ready64){
  if(!se_gmem_setup64(&child_global_memory64,main_guest_turn.space,UINT64_C(0x7e30000000)))return c->error=SE_TARGET;
  se_clipboard_text_setup64(&child_text_clipboard64,&child_global_memory64);
  child_importcensus_ready64=1;
 }
 return 0;
}
static int child_clipboard_destroy64(SeCpu*c,void*context,uint64_t owner){
 (void)context;
 if(c->execution_context!=&main_guest_turn||!child_window_class||owner!=child_native_window.handle)return c->error=SE_TARGET;
 uint64_t r8=c->r[8],r9=c->r[9],ignored=0;c->r[8]=0;c->r[9]=0;
 int rc=se_eh_guest_call64(c,child_window_class->procedure,owner,0x307,&ignored);
 c->r[8]=r8;c->r[9]=r9;return rc; /* actual WM_DESTROYCLIPBOARD WndProc */
}
static int child_importcensus_global64(SeCpu*c,uint64_t target,unsigned api){
 if(child_importcensus_init64(c))return c->error;
 int rc=se_gmem_import64(c,&child_global_memory64,api);
 static unsigned logs;if(logs++<16||rc)fprintf(stderr,"original_movable_global thunk=0x%llx api=%u status=%d full64=1\n",(unsigned long long)target,api,rc);
 return rc;
}
static int child_importcensus_clipboard64(SeCpu*c,uint64_t target,unsigned api){
 if(!child_after_strict_prefix)return c->error=SE_TARGET;
 if(child_importcensus_init64(c)||child_top_window_init(c))return c->error;
 child_text_clipboard64.destroy_notify=child_clipboard_destroy64;
 uint64_t thread=child_fixture_thread(c);if(c->error)return c->error;
 int rc=se_clipboard_text_import64(c,&child_text_clipboard64,api,thread,child_top_window.handle);
 static unsigned logs;if(logs++<16||rc)fprintf(stderr,"original_text_clipboard thunk=0x%llx api=%u tid=0x%llx status=%d process_local_ASCII_synthesis=1\n",(unsigned long long)target,api,(unsigned long long)thread,rc);
 return rc;
}
'''


def patch_importcensus_routes64(source):
    include = '#include "window_state64.h"'
    definition = 'static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){'
    if source.count(include) != 1 or source.count(definition) != 1:
        raise ValueError('expected post-EH driver anchors; no partial patch emitted')
    if 'child_importcensus_ready64' in source:
        raise ValueError('import census routing already installed')
    source = source.replace(include, include+'\n#include "clipboard_text64.h"\n#include "galaxy_accessors64.h"', 1)
    source = source.replace(definition, WRAPPERS+'\n'+definition, 1)
    start = source.index(definition)
    switch = source.index('switch(target){', start)
    for address, api in ((0x7001000210,'LOCK'), (0x7001000220,'UNLOCK'), (0x7001000230,'ALLOC')):
        pattern = rf'(?m)^case UINT64_C\({address:#x}\):([^\n]+)$'
        matches = list(re.finditer(pattern, source[switch:]))
        if len(matches) != 1:
            raise ValueError(f'expected one original Global route at {address:#x}')
        old = matches[0][0]
        replacement = (f'case UINT64_C({address:#x}):if(child_after_strict_prefix)'
                       f'return child_importcensus_global64(c,target,SE_GMEM64_{api});'+matches[0][1])
        source = source[:switch]+source[switch:].replace(old, replacement, 1)
    cases = []
    for address, api in ((0x7001000930,'GET'), (0x7001000940,'AVAILABLE'),
                         (0x7001000950,'EMPTY'), (0x7001000960,'SET'),
                         (0x7001000980,'OPEN'), (0x7001000ae0,'CLOSE')):
        label = f'case UINT64_C({address:#x}):'
        if label in source[switch:]: raise ValueError(f'clipboard route already present: {address:#x}')
        cases.append(label+f'return child_importcensus_clipboard64(c,target,SE_CLIP64_{api});')
    for address, api in ((0x7001001040,'STATS'), (0x7001001050,'APPS'),
                         (0x7001001070,'LISTENER_REGISTRAR'), (0x7001001080,'USER')):
        label = f'case UINT64_C({address:#x}):'
        if label in source[switch:]: raise ValueError(f'Galaxy accessor route already present: {address:#x}')
        cases.append(label+f'return se_galaxy_accessor_import64(c,&native_galaxy_unavailable,SE_GALAXY64_{api});')
    return source[:switch]+source[switch:].replace('switch(target){','switch(target){\n'+'\n'.join(cases),1)
