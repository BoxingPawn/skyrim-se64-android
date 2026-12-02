/* Standalone Android driver entry. The guest main has the same explicit native
 * stack as the libmain path, including launches outside the APK shell. */
#include "app/src/main/cpp/se64_process_limits.h"
#include <string.h>
#include "body_bundle64.h"
#include "se64_jit_abi64.h"
#include "crashdump64.h" /* R21 crashdump1: SE64CRASH fatal-signal forensics in driver.log */
int se64_driver_main(int argc,char **argv);
/* Optional NT pre-bundle band reservation hook (defined in nt_driver64.h when linked into
 * an NT driver; NULL in non-NT builds). Inert unless SE64_EARLY_BANDS_FIRST=1 / se64.earlybands. */
extern void se64_nt_prebundle_bands64(int argc,char **argv) __attribute__((weak));
typedef struct {int argc;char **argv;int result;} Se64DriverCall;
static void *se64_exec_guest_main(void *opaque){
    Se64DriverCall *call=opaque;
    call->result=se64_driver_main(call->argc,call->argv);
    return NULL;
}
int main(int argc,char **argv){
    se_crash_install64(); /* before the bundle load and any guest thread; SE64_CRASHDUMP=0 opts out */
    if(se64_process_limits_prepare(STDERR_FILENO))return 125;
    /* Reserve NT provider bands BEFORE dlopen(libse64bodybundle.so) when opted in, so the
     * 1.61 GB libse64bodybaseline.so maps around 0x7e3..0x7f4 and avoids ASLR double-loads. */
    if(se64_nt_prebundle_bands64)se64_nt_prebundle_bands64(argc,argv);
    /* Preflight before any guest instruction: accept either the packaged AOT
     * body bundle (Expert APK) or the clean-room on-device JIT (Lazy APK). */
    SeBodyBundleHandle64 bundle={0};
    if(se_body_bundle_load64(&bundle)!=0){
        if(!se64_jit_available64())return 126;
        fprintf(stderr,"se64_jit_preflight64 ok=1 mode=lazy\n");
    }
    pthread_attr_t attr;pthread_t thread;
    int rc=se64_driver_stack_attr(&attr);
    if(rc){fprintf(stderr,"se64_main_stack_stop attr_rc=%d\n",rc);return 125;}
    Se64DriverCall call={argc,argv,125};
    rc=pthread_create(&thread,&attr,se64_exec_guest_main,&call);
    pthread_attr_destroy(&attr);
    if(rc){fprintf(stderr,"se64_main_stack_stop create_rc=%d\n",rc);return 125;}
    rc=pthread_join(thread,NULL);
    if(rc){fprintf(stderr,"se64_main_stack_stop join_rc=%d\n",rc);return 125;}
    return call.result;
}
