"""Native diagnostic continuation at the actual original pool-wait PC.

The C call stack of the bounded prefix has unwound at its explicit stop. The
guest Win64 stack/registers remain intact. Translate actual continuation PCs
as fragments, follow their genuine RET destinations, and stop at the first
unimplemented target. No branch/register/guest return address is fabricated.
This is not an original concurrent oracle or a full-prefix snapshot format.
"""
from pathlib import Path
import re
from lift import Function
from pe64 import Image
from prepare_pool_probe import PINNED_IMAGE_SHA256

MAIN_PHASE = r'''
        if(getenv("SE64_MAIN_CONTINUE")){
         if(c.rip!=UINT64_C(0x140d02bd7)||c.error!=SE_TARGET){fprintf(stderr,"main_continue_guard_failed rip=0x%llx error=%d steps=%llu\n",(unsigned long long)c.rip,(int)c.error,(unsigned long long)c.steps);fflush(stderr);_exit(10);}
         uint64_t main_budget=UINT64_C(2000000);const char*budget_env=getenv("SE64_MAIN_STEPS");
         if(budget_env){main_budget=strtoull(budget_env,NULL,10);if(main_budget<UINT64_C(2000000)||main_budget>UINT64_C(1000000000000000))_exit(12);}
         /* Budget is a host capacity bound only; actual decode loops exceeded100M. */
         uint64_t main_start_steps=c.steps;const char*call_env=getenv("SE64_MAIN_CALL_LIMIT");
         /* Translated tail fragments currently use nested native dispatch.
          * This bounds host recursion, not the original guest stack. */
         if(call_env){unsigned long limit=strtoul(call_env,NULL,10);if(limit<64||limit>2048)_exit(12);c.call_limit=(unsigned)limit;}
         if(getenv("SE64_MAIN_FULL_STACK")){
          static SeCommittedStack64 main_stack;
          /* The generated constant comes from the pinned PE OptionalHeader.
           * Full commit is a named diagnostic profile, not a guard-page claim. */
          int checkpoint_error=c.error;c.error=0;
          if(se_stack64_full_commit(&c,&heap,SE64_PE_STACK_RESERVE,&main_stack))_exit(13);
          fprintf(stderr,"main_stack_profile fully_committed=1 reserve=%llu base=0x%llx limit=0x%llx guard_growth=0\n",(unsigned long long)SE64_PE_STACK_RESERVE,(unsigned long long)se_load(&c,c.gs_base+8,8),(unsigned long long)se_load(&c,c.gs_base+16,8));
          c.error=checkpoint_error;
         }
         /* The fixed128 prefix profile is already serialized. Actual original
          * startup reached its129th CS; expand stable native storage only now. */
         se64_watch_start_sync(&c,&guest_threads,&win,&events,&semaphores); /* opt-in SE64_WATCH_S / SE64_SYNC_TRACE; racy snapshot only */
         se64_perf_start64(&c,&guest_threads,&guest_execution); /* opt-in SE64_PERF_S perf counter dump; racy snapshot only, never takes the guest turn */
         se64_livectl_start64(&c,&guest_threads,&guest_execution,&win,&events,&semaphores); /* opt-in SE64_LIVECTL=1 control-file poller; never takes the guest turn */
         if(!se_win_expand_cs(&win,SE_WIN_CS_CEILING))_exit(13);
         if(!se_events_expand(&events,SE_EVENT_CEILING))_exit(13);
         /* Windows commit charge is RAM+pagefile (GBs); the serialized prefix used256MiB.
          * Reservations are PROT_NONE mmaps, so only touched pages cost host memory. */
         if(vm.commit_limit>UINT64_C(0x100000000)||vm.size<UINT64_C(0x100000000))_exit(13);vm.commit_limit=UINT64_C(0x100000000);main_vm_commit_expanded=1;
         fprintf(stderr,"main_vm_profile base=0x%llx size=0x%llx committed=0x%llx commit_limit=0x%llx after_strict_prefix=1 exhaustion_stops=1\n",(unsigned long long)vm.base,(unsigned long long)vm.size,(unsigned long long)vm.committed,(unsigned long long)vm.commit_limit);
         fprintf(stderr,"main_CS_profile default=%u active=%u ceiling=%u CV_limit=%u count=%u after_strict_prefix=1\n",SE_WIN_MAX_OBJECTS,win.cs_capacity,SE_WIN_CS_CEILING,SE_WIN_MAX_OBJECTS,win.cs_count);
         fprintf(stderr,"main_event_profile default=%u active=%u count=%u after_strict_prefix=1 exhaustion_stops=1\n",SE_EVENT_MAX,events.capacity,events.count);
         main_continuation_active=1;main_guest_turn.quantum=1024;c.error=0;c.step_limit=c.steps+main_budget;
         unsigned fragments=0;int status=0;uint64_t target=c.rip;
         for(;fragments<128;++fragments){
          target=c.rip;
          if(target<IMAGE_BASE||target>=IMAGE_BASE+(uint64_t)size){status=c.error=SE_TARGET;break;}
          status=dispatch(&c,target);
          fprintf(stderr,"main_continue fragment=%u target=0x%llx rip=0x%llx error=%d rcx=0x%llx rdx=0x%llx rsp=0x%llx\n",fragments,(unsigned long long)target,(unsigned long long)c.rip,status,(unsigned long long)c.r[1],(unsigned long long)c.r[2],(unsigned long long)c.r[4]);
          fprintf(stderr,"main_limits executed_steps=%llu total_steps=%llu step_limit=%llu call_depth_after_unwind=%u call_limit=%u\n",(unsigned long long)(c.steps-main_start_steps),(unsigned long long)c.steps,(unsigned long long)c.step_limit,c.call_depth,c.call_limit);
          if(status){for(unsigned reg=0;reg<16;++reg)fprintf(stderr,"main_gpr[%u]=0x%llx%s",reg,(unsigned long long)c.r[reg],reg==15?"\n":" ");break;}
         }
         if(fragments==128)status=c.error=SE_STEPS;
         uint64_t state[193];se_sem_snapshot(&semaphores,state);
         (void)se64_write_main_continuation_report64("main-continuation.json",target,c.rip,status,fragments,c.r[1],c.r[2],c.r[8],c.r[9],c.r[4],(unsigned)state[18]);
        }
'''


def patch_main(driver):
    driver = '#include "stack_profile64.h"\n#include "main_report64.h"\n' + driver
    # after guest_threads.h/win64.h so the header sees the driver's own macro configuration
    marker = '#include "guest_threads.h"'
    if driver.count(marker) != 1:
        raise ValueError('expected one guest_threads.h include for the watchdog')
    if driver.count('#include "watchdog64.h"') == 0:
        driver = driver.replace(marker, marker + '\n#include "watchdog64.h"', 1)
    elif driver.count('#include "watchdog64.h"') != 1:
        raise ValueError('expected at most one watchdog include')
    if driver.count('#include "livectl64.h"') == 0:
        driver = driver.replace('#include "watchdog64.h"', '#include "watchdog64.h"\n#include "livectl64.h"', 1)
    elif driver.count('#include "livectl64.h"') != 1:
        raise ValueError('expected at most one livectl include')
    driver = driver.replace('static int child_dispatch_armed;', 'static int main_continuation_active;\nstatic int child_dispatch_armed;', 1)
    # Once the strict checkpoint has passed, main needs the same live readonly
    # attributes provider as the children, without the prefix's16-record limit.
    attributes = 'if(!child_dispatch_armed||c->execution_context==&main_guest_turn)return fixture_platform_attributes(c);'
    if driver.count(attributes) != 1:
        raise ValueError('expected one bounded prefix attributes adapter')
    driver = driver.replace(attributes,
        'if(!child_dispatch_armed||(c->execution_context==&main_guest_turn&&!main_continuation_active))return fixture_platform_attributes(c);', 1)
    anchor = 'se_execution_refresh(&c,&main_guest_turn);\n        {uint64_t original_end='
    if driver.count(anchor) != 1:
        raise ValueError('expected one reacquired diagnostic main execution turn')
    return driver.replace(anchor, 'se_execution_refresh(&c,&main_guest_turn);\n' + MAIN_PHASE + '\n        {uint64_t original_end=', 1)


def restore_actual_wait(directory, driver, image):
    """Keep the initial stop, use unchanged original wait code after resuming."""
    if image.sha256 != PINNED_IMAGE_SHA256:
        raise ValueError('pinned original image required')
    translated = (directory / 'translated.c').read_text()
    marker = 'L_140d02bd7:\nc->rip='
    at = translated.index(marker)
    start = translated.rfind('\nint se_f_', 0, at)
    match = re.match(r'\nint se_f_([0-9a-f]+)\(SeCpu \*c\)', translated[start:])
    if not match:
        raise ValueError('unique cached pool-wait owner required')
    owner = int(match[1], 16)
    end = translated.find('\nint se_f_', at)
    old_body = translated[start:end if end >= 0 else None]
    ends = {a: b for a, b, _ in image.unwind_ranges()}
    span = ends[owner] - owner
    function = Function(image, owner, None,
                        max_instructions=max(512, min(8192, span)),
                        max_span=max(4096, min(65536, span)),
                        allow_calls=True, allow_tail=True,
                        allow_indirect_calls=True, allow_untranslated=True)
    if function.untranslated:
        raise ValueError('actual wait owner still has unsupported instructions')
    if {int(a, 16) for a in re.findall(r'^L_([0-9a-f]+):', old_body, re.M)} != set(function.instructions):
        raise ValueError('fresh wait owner differs from cached original instruction set')
    alias = function.name + '_after_prefix'
    body = function.emit().replace('int '+function.name+'(', 'int '+alias+'(', 1)
    with (directory / 'worker-locale.c').open('a') as output:
        output.write('\n'+body+'\n')
    old = f'case UINT64_C({hex(owner)}):return {function.name}(c);'
    if driver.count(old) != 1:
        raise ValueError('unique original wait dispatch case required')
    driver = driver.replace(old, f'case UINT64_C({hex(owner)}):return main_continuation_active?{alias}(c):{function.name}(c);', 1)
    anchor = '#include "worker-locale-declarations.h"'
    return driver.replace(anchor, anchor+f'\nint {alias}(SeCpu*);', 1)


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('driver', type=Path)
    parser.add_argument('--image', type=Path, required=True)
    args = parser.parse_args()
    driver = patch_main(args.driver.read_text())
    args.driver.write_text(restore_actual_wait(args.driver.parent, driver, Image(args.image)))
