/* Native guest-thread CPU ownership atop cooperative process execution.
 * Caller owns process providers/heap and joins every thread before teardown.
 * Per-thread guest storage is mapped into the common region registry, never
 * exposed as a host pointer. Embedding supplies ordered loader/TLS detach notifications; generic
 * loader state/FLS/SEH remain open; no scheduling or Windows kernel completeness claim.
 */
#ifndef SE64_GUEST_THREADS_H
#define SE64_GUEST_THREADS_H
#include "execution.h"
#include "thread64.h"
#include "vm64.h"
enum{SE_GUEST_STRIDE=0x100000,SE_GUEST_BYTES=0x90000};
typedef int(*SeGuestThreadStart)(void*,SeCpu*,uint32_t);
/* The embedder may opt a shared-start BSThread in only after matching its
 * live guest job-table entry or its declared Windows thread name. */
typedef int(*SeGuestJobIdentity)(void*,uint32_t,uint64_t,uint64_t);
typedef struct{
 uint64_t base,return_pc,tls_source,process_id,quantum;size_t tls_raw,tls_zero;
 uint32_t first_id;SeGuestThreadStart start;void*context;SeGuestJobIdentity is_job_thread;
 /* Dedicated stack VM, disjoint from other arenas. Explicit CreateThread
  * sizes follow the PE reserve=1MiB/commit=4KiB defaults: commit rounded to
  * pages, reserve requests to64KiB, commit>=default reserve to1MiB multiples.
  * Full reserve remains committed up front for __chkstk (no guard-growth or
  * VirtualQuery parity). Requests above32MiB remain named profile stops. */
 SeVm*stack32_vm;
 /* Orderly-exit hook runs on this guest thread with turn+TEB/TLS live, before
  * native.finished is published. Faults/forced termination do not run it.
  * A failure propagates as a thread fault; no successful teardown claim. */
 int(*detach)(void*,SeCpu*,uint32_t,uint32_t);void*detach_context;
}SeGuestThreadConfig;
typedef struct{uint8_t*data;uint64_t base,map_base,map_size,stack_reservation,stack_base,stack_limit;SeCpu cpu;SeExecutionTurn turn;int crt_begin;}SeGuestThreadSlot;
typedef struct{
 SeThreads native;SeExecution*execution;SeHeap*space;SeCpu providers;
 SeGuestThreadConfig config;SeGuestThreadSlot slots[SE_THREAD_MAX];
}SeGuestThreads;
/* Parallel execution is tied to the generated import bracket (bil-v1).
 * BDK shares its BSThread start address with unrelated threads, so callers
 * must independently identify the job-table entry/name before opting in. */
static inline int se_guest_thread_parallel_profile(const char*mode,const char*imports,uint64_t start,int is_job){
 if(!mode||!imports||strcmp(imports,"bil-v1"))return 0;
 int workers=!strcmp(mode,"workers")||!strcmp(mode,"workers+jobs");
 int jobs=!strcmp(mode,"jobs")||!strcmp(mode,"workers+jobs");
 return (workers&&start==UINT64_C(0x140d02a10))||(jobs&&is_job);
}
static inline int se_guest_thread_invoke(void*raw,uint64_t start,uint64_t parameter,uint32_t id,uint32_t*out){
 SeGuestThreads*p=raw;
 /* IDs are monotonic DWORD identities, independent of reusable storage. */
 pthread_mutex_lock(&p->native.gate);unsigned index;
 for(index=0;index<p->native.count;++index)if(p->native.objects[index].id==id&&!p->native.objects[index].finished)break;
 unsigned count=p->native.count;pthread_mutex_unlock(&p->native.gate);if(index>=SE_THREAD_MAX||index>=count)return SE_TARGET;
 SeGuestThreadSlot*s=&p->slots[index];
 const char*parallel_mode=getenv("SE64_PARALLEL_THREADS");
 const char*import_mode=getenv("SE64_PARALLEL_IMPORTS");
 /* Fail closed until the generated dispatcher opts into the BIL wrapper. */
 s->turn=(SeExecutionTurn){.process=p->execution,.held=0,.quantum=p->config.quantum,.space=p->space};
 if(se_execution_enter(&s->turn))return SE_TARGET;
 if(!s->data){se_execution_leave(&s->turn);return SE_TARGET;}
 /* Identity callbacks may inspect the live guest job table; evaluate them
  * only while holding the process turn, before enabling parallel dispatch. */
 int is_job=p->config.is_job_thread&&p->config.is_job_thread(p->config.context,id,start,parameter);
 s->turn.parallel=se_guest_thread_parallel_profile(parallel_mode,import_mode,start,is_job)||se_execution_parallel_child64(p->execution,start);
 se_ct_identity64(id,s->turn.parallel);
 /* One admission record per native thread, only for an explicitly named mode. */
 if(parallel_mode)fprintf(stderr,"guest_parallel64 id=%u start=0x%llx selected=%d job=%d\n",id,(unsigned long long)start,s->turn.parallel,is_job);
 SeThreadLayout l={.teb=s->base+0x80000,.stack_base=s->stack_base,.stack_limit=s->stack_limit,.tls_vector=s->base+0x81000,.tls_data=s->base+0x82000,.tls_source=p->config.tls_source,.process_id=p->config.process_id,.tls_raw=p->config.tls_raw,.tls_zero=p->config.tls_zero,.tls_slots=64,.tls_index=0};
 int rc=se_thread_cpu(&s->cpu,&p->providers,p->space->regions,p->space->count,&l,id,start,parameter,p->config.return_pc);
 if(s->turn.parallel){s->cpu.region_gate=&p->space->regions_gate;s->cpu.region_count_shared=&p->space->count;se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_BIND);}
 if(!rc)rc=se_execution_bind(&s->cpu,&s->turn,p->config.quantum);
#ifdef SE64_MANAGED_BACKING64
 if(!rc)(void)se_identity_bind_cpu64(&s->cpu);
#endif
 if(!rc&&p->config.start){
  int native_scope=se_execution_parallel_all64(&s->turn)&&s->turn.parallel;
  if(native_scope)++s->turn.import_depth;
  rc=p->config.start(p->config.context,&s->cpu,id);
  if(native_scope)--s->turn.import_depth;
 }
 if(!rc&&s->turn.parallel&&se_execution_leave(&s->turn))rc=SE_TARGET;
 if(!rc&&s->turn.parallel)se_execution_epoch_resume64(&s->turn);
 if(!rc){if(!s->cpu.dispatch)rc=SE_TARGET;else rc=s->cpu.dispatch(&s->cpu,start);}
 if(s->turn.parallel&&!s->turn.held&&se_execution_enter(&s->turn))return SE_TARGET;
 /* Capture the genuine exit code before any detach callback runs. */
 uint32_t captured_code=rc==SE_GUEST_THREAD_EXIT?(uint32_t)s->cpu.r[1]:s->crt_begin?0:(uint32_t)s->cpu.r[0];
 int explicit_exit=rc==SE_GUEST_THREAD_EXIT;
 int normal_return=!rc&&s->cpu.rip==p->config.return_pc;
 if((explicit_exit||normal_return)&&p->config.detach){
  uint32_t code=captured_code;
  int terminal=s->cpu.error;s->cpu.error=0;
  int native_scope=se_execution_parallel_all64(&s->turn)&&s->turn.parallel;
  if(native_scope)++s->turn.import_depth;
  int detach_rc=p->config.detach(p->config.detach_context,&s->cpu,id,code);
  if(native_scope)--s->turn.import_depth;
  if(detach_rc||s->cpu.error){rc=s->cpu.error?s->cpu.error:detach_rc;explicit_exit=normal_return=0;}
  else s->cpu.error=terminal;
 }
 if(explicit_exit){*out=captured_code;rc=SE_OK;}
 else if(normal_return){*out=captured_code;if(s->crt_begin)rc=SE_THREAD_CRT_RETURN;}
 else if(!rc)rc=SE_TARGET;
 if(se_execution_leave(&s->turn))return SE_TARGET;se_ct_finish64();return rc;
}
static inline int se_guest_threads_setup(SeGuestThreads*p,SeExecution*execution,SeHeap*space,const SeCpu*providers,const SeGuestThreadConfig*config){
 if(!execution||!space||!providers||!config||!config->base||(config->base&(SE_GUEST_STRIDE-1))||config->base>UINT64_MAX-(uint64_t)SE_THREAD_MAX*SE_GUEST_STRIDE||!config->return_pc||!config->quantum||config->tls_raw>0xe000||config->tls_zero>0xe000-config->tls_raw)return EINVAL;
 if(config->stack32_vm){SeVm*v=config->stack32_vm;
  if(v->space!=space||!v->base||v->count||v->committed||
     (v->base<config->base+(uint64_t)SE_THREAD_MAX*SE_GUEST_STRIDE&&config->base<v->base+v->size)||
     (v->base<space->base+space->size&&space->base<v->base+v->size))return EINVAL;
 }
 memset(p,0,sizeof(*p));p->execution=execution;p->space=space;p->providers=*providers;p->config=*config;
 return se_threads_setup(&p->native,config->first_id,se_guest_thread_invoke,p);
}
/* No implicit cancellation. EBUSY preserves every live/suspended CPU and map. */
static inline int se_guest_threads_destroy(SeCpu*c,SeGuestThreads*p,SeExecutionTurn*turn){
 if(!turn->held||turn->process!=p->execution)return EPERM;
 unsigned count=p->native.count;int rc=se_threads_destroy(&p->native);if(rc)return rc;
 for(unsigned i=0;i<count;++i){SeGuestThreadSlot*s=&p->slots[i];if(!s->data)continue;size_t j;
  for(j=p->space->base_count;j<p->space->count;++j)if(p->space->regions[j].base==s->map_base&&p->space->regions[j].data==s->data+(s->map_base-s->base)&&!p->space->owned[j])break;
  if(j==p->space->count)return EINVAL;
  pthread_rwlock_wrlock(&p->space->regions_gate);--p->space->count;p->space->regions[j]=p->space->regions[p->space->count];p->space->owned[j]=p->space->owned[p->space->count];se_regions_unlock64(&p->space->regions_gate);
#ifdef SE64_MANAGED_BACKING64
  if(se_identity_owns64(s->data,SE_GUEST_BYTES)){if(se_owner_unmap64(s->data,SE_GUEST_BYTES))abort();}else free(s->data);
#else
  free(s->data);
#endif
  s->data=NULL;
  if(s->stack_reservation&&!se_vm_release(c,p->config.stack32_vm,s->stack_reservation,0,0x8000))return EINVAL;
 }
 se_execution_refresh(c,turn);return 0;
}
/* Replace only a joined owner's borrowed view, under the shared map gate.
 * Keeping the old allocation alive until native creation succeeds allows an
 * allocation/profile failure to restore its bytes and mapping exactly. */
static inline int se_guest_thread_replace_view(SeCpu*c,SeHeap*h,const SeGuestThreadSlot*old,const SeGuestThreadSlot*next){
 if(!old->data)return se_heap_map(c,h,next->map_base,next->map_size,next->data+(next->map_base-next->base),0);
 pthread_mutex_lock(&h->gate);pthread_rwlock_wrlock(&h->regions_gate);
 size_t slot=h->count;
 for(size_t j=h->base_count;j<h->count;++j)if(!h->owned[j]&&h->regions[j].base==old->map_base&&h->regions[j].data==old->data+(old->map_base-old->base)){slot=j;break;}
 int rc=0;
 if(slot==h->count)rc=SE_TARGET;
 for(size_t j=0;!rc&&j<h->count;++j)if(j!=slot){SeRegion*r=&h->regions[j];if(next->map_base<r->base+r->size&&r->base<next->map_base+next->map_size)rc=SE_MEMORY;}
 if(!rc)h->regions[slot]=(SeRegion){next->map_base,next->map_size,next->data+(next->map_base-next->base),1};
 se_regions_unlock64(&h->regions_gate);pthread_mutex_unlock(&h->gate);
 if(rc)c->error=rc;return rc;
}
/* Microsoft Thread Stack Size / CreateThread. Pure size calculation, so an
 * unsupported envelope cannot publish a native thread or change guest memory. */
static inline int se_guest_stack_reserve64(SeCpu*c,uint64_t stack,uint32_t flags,uint64_t*reserve){
 if(!stack){*reserve=0;return 0;} /* preserve strict-prefix default slot */
 if(stack>(UINT64_C(32)<<20))return se_capacity_stop64(c,"guest_thread_stack_bytes",0,UINT64_C(32)<<20,stack),c->error;
 uint64_t size=(stack+0xfff)&~UINT64_C(0xfff);
 if(flags&0x10000u)size=(size+0xffff)&~UINT64_C(0xffff);
 else if(size<0x100000)size=0x100000;
 else size=(size+0xfffff)&~UINT64_C(0xfffff);
 *reserve=size;return 0;
}
static inline uint64_t se_guest_thread_create_kind(SeCpu*c,SeExecutionTurn*turn,SeGuestThreads*p,uint64_t security,uint64_t stack,uint64_t start,uint64_t parameter,uint32_t flags,uint64_t id_out,int crt_begin){
 int explicit32=stack!=0;uint64_t reserve=0;
 if(!turn->held||turn->process!=p->execution||turn->space!=p->space||security||(explicit32&&(!p->config.stack32_vm||crt_begin))||!start||flags&~0x10004u){c->error=SE_TARGET;return 0;}
 if(se_guest_stack_reserve64(c,stack,flags,&reserve))return 0;
 if(id_out&&!se_ptr(c,id_out,4,1))return 0;
 pthread_mutex_lock(&p->native.gate);
 if(p->native.next_id>UINT32_MAX-4){pthread_mutex_unlock(&p->native.gate);c->error=SE_TARGET;return 0;}
 int available=se_thread_available_slot_locked(&p->native);
 if(available<0){pthread_mutex_unlock(&p->native.gate);return se_capacity_stop64(c,"guest_thread_slots",p->native.count,SE_THREAD_MAX,1);}
 unsigned index=(unsigned)available;SeGuestThreadSlot*s=&p->slots[index];
 /* Native completion is not enough: join before touching its CPU/TEB/TLS. */
 if(s->data&&se_thread_join_locked(&p->native.objects[index])){pthread_mutex_unlock(&p->native.gate);c->error=SE_TARGET;return 0;}
 pthread_mutex_unlock(&p->native.gate);
 SeGuestThreadSlot previous=*s,next={0};next.crt_begin=crt_begin;next.base=p->config.base+(uint64_t)index*SE_GUEST_STRIDE;
 next.map_base=next.base;next.map_size=SE_GUEST_BYTES;next.stack_base=next.base+0x80000;next.stack_limit=next.base;
 #ifdef SE64_MANAGED_BACKING64
 /* Reused identity slots stage in ordinary checked storage. Old bytes and
  * descriptors survive every later allocation/publication/thread failure. */
 if(se_identity_active64()&&!previous.data){next.data=se_owner_map64(next.base,SE_GUEST_BYTES,PROT_READ|PROT_WRITE);if(next.data==MAP_FAILED)next.data=NULL;}
 else next.data=calloc(SE_GUEST_BYTES,1);
#else
 next.data=calloc(SE_GUEST_BYTES,1);
#endif
 if(!next.data){se_win_error(c,8);return 0;}
 SeVm*v=p->config.stack32_vm;uint64_t previous_cursor=explicit32?v->cursor:0;int new_stack=0,published=0;
 if(explicit32){
  next.stack_reservation=previous.stack_base-previous.stack_limit==reserve?previous.stack_reservation:0;
  if(!next.stack_reservation){
   next.stack_reservation=se_vm_reserve(c,v,0,reserve,0x2000,4);
   if(!next.stack_reservation)goto failed;new_stack=1;
   /* Preserve the accepted full-commit PE reserve profile (__chkstk has no
    * guard-growth provider here). Newly committed pages are zero-filled. */
   if(!se_vm_commit(c,v,next.stack_reservation,reserve,4))goto failed;
  }
  next.stack_base=next.stack_reservation+reserve;next.stack_limit=next.stack_reservation;
  next.map_base=next.base+0x80000;next.map_size=SE_GUEST_BYTES-0x80000;
 }
 if(se_guest_thread_replace_view(c,p->space,&previous,&next))goto failed;
 published=1;*s=next;
 uint64_t h=se_thread_create(c,&p->native,0,0,start,parameter,flags&4u,id_out);
 if(!h)goto failed;
 /* A newly started native thread cannot execute guest code until this
  * creator releases the process turn. Clear a reused stack before that. */
 if(explicit32&&!new_stack){uint8_t*bytes=se_ptr(c,next.stack_limit,reserve,1);if(!bytes)abort();memset(bytes,0,(size_t)reserve);
  /* lpThreadId can itself point inside this recycled stack mapping. */
  if(id_out>=next.stack_limit&&id_out<=next.stack_base-4)se_store(c,id_out,p->native.objects[index].id,4);
 }
 if(previous.stack_reservation&&previous.stack_reservation!=next.stack_reservation&&!se_vm_release(c,v,previous.stack_reservation,0,0x8000))abort();
 #ifdef SE64_MANAGED_BACKING64
 if(previous.data&&se_identity_owns64(previous.data,SE_GUEST_BYTES)){
  SeGuestThreadSlot staged=next;
  if(se_identity_replace64(previous.data,SE_GUEST_BYTES,next.data))abort();
  next.data=previous.data;
  if(se_guest_thread_replace_view(c,p->space,&staged,&next))abort();
  /* A real pthread can already be queued in s->turn while the creator
   * still owns the process turn. Never overwrite its live queue/CPU state. */
  s->data=next.data;free(staged.data);previous.data=NULL;
 }
#endif
 free(previous.data);return h;
failed:
 if(published){
  if(previous.data){if(se_guest_thread_replace_view(c,p->space,&next,&previous))abort();}
  else se_vm_remove_view(c,&(SeVm){.space=p->space},next.map_base);
  *s=previous;
 }
 if(new_stack&&!se_vm_release(c,v,next.stack_reservation,0,0x8000))abort();
 if(explicit32)v->cursor=previous_cursor;
 #ifdef SE64_MANAGED_BACKING64
 if(se_identity_owns64(next.data,SE_GUEST_BYTES)){if(se_owner_unmap64(next.data,SE_GUEST_BYTES))abort();}else free(next.data);
#else
 free(next.data);
#endif
 se_execution_refresh(c,turn);return 0;
}
static inline uint64_t se_guest_thread_create(SeCpu*c,SeExecutionTurn*turn,SeGuestThreads*p,uint64_t security,uint64_t stack,uint64_t start,uint64_t parameter,uint32_t flags,uint64_t id_out){
 return se_guest_thread_create_kind(c,turn,p,security,stack,start,parameter,flags,id_out,0);
}
/* Bounded successful _beginthread profile: Win64 void(void*) callback,
 * default guest stack/private TEB/static TLS, immediate start, full64 handle.
 * Loader/CRT attach-detach notifications, explicit _endthread, nondefault
 * stack sizing and CRT errno/resource-failure mapping remain unsupported. */
static inline int se_guest_beginthread_import(SeCpu*c,SeExecutionTurn*turn,SeGuestThreads*p){
 uint64_t start=se_winarg(c,0),parameter=se_winarg(c,2);uint32_t stack=(uint32_t)se_winarg(c,1);
 if(c->error)return c->error;
 if(!start||stack)return c->error=SE_TARGET;
 uint64_t h=se_guest_thread_create_kind(c,turn,p,0,0,start,parameter,0,0,1);
 if(c->error)return c->error;
 /* No fake successful NULL return or incomplete errno contract on failure. */
 if(!h)return c->error=SE_TARGET;
 return se_crt_return(c,h);
}
static inline int se_guest_thread_create_import(SeCpu*c,SeExecutionTurn*turn,SeGuestThreads*p){
 uint64_t security=se_winarg(c,0),stack=se_winarg(c,1),start=se_winarg(c,2),parameter=se_winarg(c,3),flags=se_winarg(c,4),id=se_winarg(c,5);if(c->error)return c->error;
 uint64_t result=se_guest_thread_create(c,turn,p,security,stack,start,parameter,(uint32_t)flags,id);if(c->error)return c->error;return se_crt_return(c,result);
}
#endif
