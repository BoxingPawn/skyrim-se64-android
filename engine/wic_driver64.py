"""Typed WIC integration applied at the end of child_pool_probe.patch_driver.
Staging, HOST recipe and Android provider linking are explicit. Generated
original code remains private; all WIC runtime routes require an armed turn.
"""
STAGED_WIC64=('wic64.h','wic_guids64.h','wic_native64.h','wic_native64.c','wic_paths64.h')

def patch_wic_driver64(source):
    if '#include "wic64.h"' in source:
        raise ValueError('WIC driver already patched')
    def once(old,new):
        nonlocal source
        if source.count(old)!=1:
            raise ValueError('WIC integration anchor count %d: %s'%(source.count(old),old[:80]))
        source=source.replace(old,new,1)
    once('#include "istream_hglobal64.h"','#include "istream_hglobal64.h"\n#include "wic64.h"\n#include "wic_paths64.h"')
    # The existing audio entry is also the common CoCreateInstance entry. WIC
    # must be identified before its audio-module preconditions are evaluated.
    once('static int child_create_audio(SeCpu*c){',
         'static int child_wic_maybe_create64(SeCpu*c,int*handled);\nstatic int child_create_audio(SeCpu*c){\n int wic_handled=0;int wic_rc=child_wic_maybe_create64(c,&wic_handled);if(wic_handled||wic_rc)return wic_rc;')
    shim=r'''static SeWic64 child_wic64;static SeWicPaths64 child_wic_paths64;static int child_wic_ready64;
static int child_wic_setup64(SeCpu*c,SeExecutionTurn*turn){
 if(se_wic_paths_setup64(c,&child_wic_paths64,&platform_mapping,&folder_state))return c->error;
 if(!child_istreams_ready&&child_istream_setup(c,turn))return c->error;
 if(se_wic_setup64(c,&child_wic64,main_guest_turn.space,UINT64_C(0x7d6b000000),&child_istreams,&child_wic_paths64.folders,platform_attributes.guest_cwd))return c->error;
 child_wic_ready64=1;se_execution_refresh(c,turn);return c->error;
}
static int child_wic_maybe_create64(SeCpu*c,int*handled){
 *handled=0;
 /* Prefix path is byte-for-byte untouched: no GUID reads/setup before arm. */
 if(!child_dispatch_armed)return 0;
 if(c->error)return c->error;
 uint64_t clsid=se_winarg(c,0);const uint8_t*g=se_ptr(c,clsid,16,0);if(c->error)return c->error;
 if(!se_wic_eq64(g,se_wic_guid_factory_class64))return 0;
 *handled=1;SeExecutionTurn*turn=c->execution_context;
 if(!turn||!turn->held||!main_guest_turn.space)return c->error=SE_TARGET;
 /* Validate the real import before lazy setup allocates guest table storage.
  * Out-of-profile activation must not mutate guest heap/registry state. */
 uint64_t logical=child_fixture_thread(c),outer=se_winarg(c,1),context=se_winarg(c,2),iid=se_winarg(c,3),out=se_winarg(c,4);
 if(c->error)return c->error;
 if(!com_thread.process||!com_thread.references||com_thread.thread!=logical||!pthread_equal(com_thread.owner,pthread_self())||outer||(uint32_t)context!=1)return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 const uint8_t*interface_guid=se_ptr(c,iid,16,0);if(c->error)return c->error;
 if(!out||(!se_wic_eq64(interface_guid,se_wic_guid_factory64)&&!se_wic_eq64(interface_guid,se_wic_guid_unknown64)))return se_wic_create64(c,&child_wic64,&com_thread,logical);
 if(!se_ptr(c,out,8,1))return c->error;
 if(!child_wic_ready64&&child_wic_setup64(c,turn))return c->error;
 uint64_t pc=c->rip;int rc=se_wic_create64(c,&child_wic64,&com_thread,logical);
 fprintf(stderr,"original_CoCreateInstance_WIC callsite=0x%llx result=0x%llx status=%d lossless_bmp_png_profile=1\n",(unsigned long long)pc,(unsigned long long)c->r[0],rc);return rc;
}
static int child_wic_call64(SeCpu*c,uint64_t target){
 SeExecutionTurn*turn=c->execution_context;
 if(!child_dispatch_armed||!turn||!turn->held||!child_wic_ready64)return c->error=SE_TARGET;
 uint64_t pc=c->rip,self=se_winarg(c,0);int rc=se_wic_dispatch64(c,&child_wic64,target);static unsigned logs;
 if(logs++<128||rc)fprintf(stderr,"original_WIC target=0x%llx callsite=0x%llx self=0x%llx result=0x%llx status=%d lossless_bmp_png_profile=1\n",(unsigned long long)target,(unsigned long long)pc,(unsigned long long)self,(unsigned long long)c->r[0],rc);
 return rc;
}
'''
    once('static int fixture_file_call(SeCpu*c,unsigned operation){',shim+'static int fixture_file_call(SeCpu*c,unsigned operation){')
    once('switch(target){','if(se_wic_is_thunk64(target))return child_wic_call64(c,target);\nswitch(target){')
    # Every WIC provider operation holds the execution turn through native
    # codec/file use. At process termination the main turn excludes all WIC
    # users; waiters can never re-enter because _exit follows immediately.
    once('if(child_dispatch_armed){if(fflush(output)||fclose(output))_exit(8);_exit(0);}',
         'if(child_dispatch_armed){if(!main_guest_turn.held)_exit(8);if(child_wic_ready64){se_wic_destroy64(&child_wic64);child_wic_ready64=0;}if(fflush(output)||fclose(output))_exit(8);_exit(0);}')
    once('    if(vm_ready&&se_vm_destroy(&c,&vm))abort();',
         '    if(child_wic_ready64){se_wic_destroy64(&child_wic64);child_wic_ready64=0;}\n    if(vm_ready&&se_vm_destroy(&c,&vm))abort();')
    return source


def patch_wic_host_recipe64(recipe):
    """Add the native provider without changing the runtime export ABI block.

    Root applies this to build-main-local.sh after merging this source. Remote
    staging applies it automatically. Idempotent for an already wired recipe.
    """
    lines = recipe.splitlines(keepends=True)
    indexes = [i for i, line in enumerate(lines)
               if 'child-locale-driver.o' in line and '-o child-local-driver' in line]
    if len(indexes) != 1:
        raise ValueError('expected one HOST driver link command')
    i = indexes[0]
    if 'wic-native.o' not in lines[i]:
        if lines[i].count('child-locale-driver.o') != 1:
            raise ValueError('ambiguous HOST driver object anchor')
        anchor = 'child-locale-driver.o' + (' $runtime_exports' if 'child-locale-driver.o $runtime_exports' in lines[i] else '')
        lines[i] = lines[i].replace(anchor, anchor+' wic-native.o', 1)
    if '-lz' not in lines[i].split():
        if lines[i].count('-lm') != 1:
            raise ValueError('missing HOST math library anchor')
        lines[i] = lines[i].replace('-lm', '-lz -lm', 1)
    result = ''.join(lines)
    compile_line = 'gcc $flags -c wic_native64.c -o wic-native.o\n'
    if compile_line not in result:
        anchor = '# BEGIN generated driver_exports64.py'
        if anchor in result:
            # Keep the provider compilation outside the generated export block.
            result = result.replace(anchor, compile_line+anchor, 1)
        else:
            result = result.replace(lines[i], compile_line+lines[i], 1)
    return result


if __name__ == '__main__':
    import argparse
    from pathlib import Path
    parser = argparse.ArgumentParser(description='Wire WIC into a HOST build recipe; preserve export ABI')
    parser.add_argument('input', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    args.output.write_text(patch_wic_host_recipe64(args.input.read_text()))
