/* SE64 live control file (se64.ctl) -- chunk F1 of the 30 fps plan.
 *
 * A plain text file next to se64.env is polled by a DETACHED NON-GUEST helper
 * thread every 2 s. The thread NEVER takes the guest execution turn: applies
 * only borrow the SeExecution admission queue mutex (the turn-boundary
 * serialization point every waiter already uses), and perf/watch only arm
 * their existing racy read-only samplers. With no SE64_LIVECTL=1 at boot (or
 * no control file at runtime) there is ZERO behaviour change: no thread is
 * created and no gate consults an override.
 *
 * File format (see docs/SE64-LIVECTL.md for the device procedure):
 *   - lines KEY=VALUE; blank lines and lines starting with '#' are comments;
 *   - a MANDATORY seq=<n> line (decimal, >=1) is the version stamp; the poller
 *     applies a file only when its seq is STRICTLY GREATER than the last
 *     applied/rejected one (stale/duplicate content is skipped);
 *   - the last byte must be '\n' (torn-write guard: push via tmp file + mv);
 *   - the FIRST occurrence of a key wins; duplicates are logged+rejected;
 *   - unknown keys and well-known-but-refused keys are logged and ignored;
 *   - a key/line reject never aborts the rest of the file: every valid key of
 *     the freshest seq is applied; only a missing seq / torn tail / >64 KiB
 *     rejects the whole file. Identical file bytes are never reprocessed.
 *
 * Apply is split into two atomic groups, each under the admission queue mutex
 * between turns: (1) the turn knobs (policy/quanta) via
 * se_execution_live_update64, (2) the per-call lane switch overrides. No turn
 * holder can observe a half-applied group. One marker line
 *   se64_livectl apply seq=<n> now_ns=<mono> presents=<p> KEY=value ...
 * lists every APPLIED key; rejections log
 *   se64_livectl reject key=<k> reason=<r>            (parse time)
 *   se64_livectl reject seq=<n> key=<k> reason=<r>    (apply time)
 * Both go through the overridable se64_livectl_log64 hook (stderr by default).
 *
 * Two poll targets (Android fix, R21): the app-private primary
 * (SE64_LIVECTL_FILE = <filesDir>/se64.ctl) and, when set, the legacy device
 * run-dir path (SE64_LIVECTL_FILE_ALT), consulted only while the primary has
 * nothing new. Each target keeps its own content-hash dedupe; the seq stamp
 * is global, so the same bytes in both targets apply once (the second sight
 * logs one stale_seq). A target that EXISTS but cannot be opened/read is no
 * longer silent: one rate-limited line (60 s shared window)
 *   se64_livectl reject key=file[_alt] reason=open_errno_<n>|read_errno_<n>
 * (device case: a shell-pushed 0660 shell:ext_obb_rw file in the FUSE obb run
 * dir is EACCES for the app uid, which requests no storage permissions).
 * Liveness proof, at most one line per 60 s (first on the first cycle):
 *   se64_livectl alive polls=<n> applied=<m>
 * An absent file (ENOENT) stays fully silent: zero behaviour change unarmed.
 *
 * REFUSED live (recognized, logged, never applied): SE64_PARALLEL_EPOCH,
 * SE64_PARALLEL_THREADS, SE64_PARALLEL_IMPORTS, SE64_PARALLEL_DISPATCH (the
 * epoch/safepoint admission protocol is armed once in se_execution_setup),
 * SE64_SPINWAIT_YIELD and SE64_TURN_PRIORITY (admission-protocol change for
 * waiters already queued under the old protocol), SE64_D3D11_PERMANENT_WINDOWS
 * (guest window region-table lifetime invariant), SE64_LIVECTL/SE64_LIVECTL_FILE
 * (boot-only). SE64_CORE_PLAN applies only when a plan was enabled at boot
 * (EACCES otherwise): threads bound under a disabled plan were never
 * registered. SE64_TURN_POLICY accepts only fifo|main-first (the alternating
 * main-v1 profiles are boot diagnostics, not live-switchable).
 */
#ifndef SE64_LIVECTL64_H
#define SE64_LIVECTL64_H
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "drvlog64.h" /* se64_log_tick64: bounded stderr sink tick (no-op unless SE64_QUIET_LOG=1) */
#include "livectl_switch64.h"
#include "execution.h"
#include "perfstats64.h"
#include "watchdog64.h"

#define SE64_LIVECTL_MAX64 65536u      /* control file byte ceiling */
#define SE64_LIVECTL_POLL_S 2           /* fixed poll period */
#define SE64_LIVECTL_MAXTEXT64 256      /* longest single value (core plan) */
#define SE64_LIVECTL_MARKER_MAX64 1024

/* ---- keys ------------------------------------------------------------------ */
enum{
 SE64_LIVECTL_K_SEQ=0,
 SE64_LIVECTL_K_TURN_POLICY,
 SE64_LIVECTL_K_TURN_QUANTUM,
 SE64_LIVECTL_K_TURN_WORKER_QUANTUM,
 SE64_LIVECTL_K_TURN_MAINWAIT_QUANTUM,
 SE64_LIVECTL_K_CORE_PLAN,
 SE64_LIVECTL_K_PERF_S,
 SE64_LIVECTL_K_WATCH_S,
 SE64_LIVECTL_K_SYNC_WAKE_ONE,      /* switch 0 */
 SE64_LIVECTL_K_LANE_IMPORTS,       /* switch 1 */
 SE64_LIVECTL_K_LANE_V3,            /* switch 2 */
 SE64_LIVECTL_K_LANE_D3D11,         /* switch 3 */
 SE64_LIVECTL_K_LANE_STATS,         /* switch 4 */
 SE64_LIVECTL_K_SLEEP0_BACKOFF,     /* switch 5 */
 SE64_LIVECTL_K_LANE_D3D11_MAP,     /* switch 6 */
 SE64_LIVECTL_K_STT_BACKOFF,        /* switch 8 (7 = apply-forced pw) */
 SE64_LIVECTL_K_TURN_PREEMPT_FIRST, /* switch 9 */
 SE64_LIVECTL_K_COUNT
};
static inline int se64_livectl_switch_of_key64(int k){
 switch(k){
  case SE64_LIVECTL_K_SYNC_WAKE_ONE:return 0;
  case SE64_LIVECTL_K_LANE_IMPORTS:return 1;
  case SE64_LIVECTL_K_LANE_V3:return 2;
  case SE64_LIVECTL_K_LANE_D3D11:return 3;
  case SE64_LIVECTL_K_LANE_STATS:return 4;
  case SE64_LIVECTL_K_SLEEP0_BACKOFF:return 5;
  case SE64_LIVECTL_K_LANE_D3D11_MAP:return 6;
  case SE64_LIVECTL_K_STT_BACKOFF:return 8;
  case SE64_LIVECTL_K_TURN_PREEMPT_FIRST:return 9;
  default:return -1;}
}
/* Reject reasons; names are part of the log contract. */
enum{
 SE64_LIVECTL_R_OK=0,
 SE64_LIVECTL_R_MISSING_SEQ,
 SE64_LIVECTL_R_TORN_TAIL,
 SE64_LIVECTL_R_TOO_LONG,
 SE64_LIVECTL_R_DUP_KEY,
 SE64_LIVECTL_R_BAD_VALUE,
 SE64_LIVECTL_R_UNKNOWN_KEY,
 SE64_LIVECTL_R_REFUSED_ADMISSION,  /* epoch/parallel/spinwait/priority protocol */
 SE64_LIVECTL_R_REFUSED_PW,         /* permanent-window lifetime invariant */
 SE64_LIVECTL_R_REFUSED_BOOT,       /* boot-only env (SE64_LIVECTL*) */
 SE64_LIVECTL_R_STALE_SEQ,          /* poller only */
 SE64_LIVECTL_R_CORE_EACCES,        /* apply only (boot-disabled plan) */
 SE64_LIVECTL_R_CORE_BAD_PLAN,      /* apply only (grammar) */
 SE64_LIVECTL_R_SAMPLER_REFUSED,    /* apply only (turn knobs/switches without exec; perf/watch late start w/o pointers) */
 SE64_LIVECTL_R_COUNT
};
static inline const char*se64_livectl_reason_name64(int r){
 static const char*const n[]={"ok","missing_seq","torn_tail","too_long","dup_key","bad_value",
  "unknown_key","refused_admission","refused_permanent_windows","refused_boot_only",
  "stale_seq","core_plan_boot_disabled","core_plan_bad","sampler_refused"};
 return r>=0&&r<(int)(sizeof n/sizeof n[0])?n[r]:"?";
}
static inline const char*se64_livectl_key_name64(int k){
 static const char*const n[]={"seq","SE64_TURN_POLICY","SE64_TURN_QUANTUM","SE64_TURN_WORKER_QUANTUM","SE64_TURN_MAINWAIT_QUANTUM",
  "SE64_CORE_PLAN","SE64_PERF_S","SE64_WATCH_S","SE64_SYNC_WAKE_ONE","SE64_LANE_IMPORTS","SE64_LANE_V3",
  "SE64_LANE_D3D11","SE64_LANE_STATS","SE64_SLEEP0_BACKOFF","SE64_LANE_D3D11_MAP","SE64_STT_BACKOFF","SE64_TURN_PREEMPT_FIRST"};
 return k>=0&&k<SE64_LIVECTL_K_COUNT?n[k]:"?";
}

/* One parsed control request (values are already range-checked). */
typedef struct{
 uint64_t seq;int have_seq;
 int have_policy;int policy;
 int have_quantum;uint64_t quantum;
 int have_worker_quantum;uint64_t worker_quantum;
 int have_mainwait_quantum;uint64_t mainwait_quantum;
 int have_core_plan;char core_plan[SE64_LIVECTL_MAXTEXT64];
 int have_perf_s;unsigned perf_s;
 int have_watch_s;unsigned watch_s;
 uint64_t switch_mask,switch_val; /* bit switch_id: applied / its 0|1 value */
 uint64_t now_ns;
 unsigned n_rejects;
 struct{char key[64];int reason;int at_apply;}rejects[24];
}Se64LivectlReq64;
static inline void se64_livectl_note_reject64(Se64LivectlReq64*q,const char*key,int reason,int at_apply){
 if(q->n_rejects>=(unsigned)(sizeof q->rejects/sizeof q->rejects[0]))return;
 snprintf(q->rejects[q->n_rejects].key,sizeof q->rejects[q->n_rejects].key,"%.63s",key?key:"-");
 q->rejects[q->n_rejects].reason=reason;q->rejects[q->n_rejects].at_apply=at_apply;++q->n_rejects;
}

/* Program context: one per process (only one poller ever exists). */
typedef struct{
 const SeCpu*main_cpu;SeGuestThreads*threads;SeExecution*exec;SeWin*win;
 SeEvents*events;SeSemaphores*sems;
 char path[SE64_LIVECTL_MAXTEXT64];
 char path2[SE64_LIVECTL_MAXTEXT64]; /* optional second poll target ("" = none) */
 uint64_t last_seq;             /* last applied/rejected seq (0 = none) */
 uint64_t last_content_hash;    /* FNV-1a of the last processed file content */
 uint64_t last_content_hash2;   /* per-target dedupe: alt target never reprocesses */
 uint64_t applied;              /* count of applied requests (marker lines) */
 uint64_t polls;                /* completed poll cycles (liveness line) */
 uint64_t alive_last_ns;        /* last `alive` line (>= 60 s apart) */
 uint64_t ioerr_last_ns;        /* rate-limit window for open_errno/read_errno lines */
 int poller_started;
 char buf[SE64_LIVECTL_MAX64+1];size_t size;
}Se64LivectlCtx64;
static Se64LivectlCtx64 se64_livectl_ctx64;

/* Logging hook: one complete line WITHOUT the trailing newline. Contracts
 * replace this pointer to capture the exact marker text without dup2. */
static void se64_livectl_log_stderr64(const char*line){fputs(line,stderr);fputc('\n',stderr);fflush(stderr);}
static void(*se64_livectl_log64)(const char*line)=se64_livectl_log_stderr64;

static inline uint64_t se64_livectl_now_ns64(void){struct timespec ts;if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;return (uint64_t)ts.tv_sec*UINT64_C(1000000000)+(uint64_t)ts.tv_nsec;}
static inline uint64_t se64_livectl_fnv64(const char*p,size_t n){uint64_t h=UINT64_C(0xcbf29ce484222325);for(size_t i=0;i<n;++i){h^=(uint8_t)p[i];h*=UINT64_C(0x100000001b3);}return h;}

/* ---- parser (pure; direct-callable from contracts) ------------------------- */
static inline int se64_livectl_key_of64(const char*k,size_t n){
#define SE64_LIVECTL_KEY64(lit,id) if(n==sizeof(lit)-1&&!memcmp(k,lit,sizeof(lit)-1))return id;
 SE64_LIVECTL_KEY64("seq",SE64_LIVECTL_K_SEQ)
 SE64_LIVECTL_KEY64("SE64_TURN_POLICY",SE64_LIVECTL_K_TURN_POLICY)
 SE64_LIVECTL_KEY64("SE64_TURN_QUANTUM",SE64_LIVECTL_K_TURN_QUANTUM)
 SE64_LIVECTL_KEY64("SE64_TURN_WORKER_QUANTUM",SE64_LIVECTL_K_TURN_WORKER_QUANTUM)
 SE64_LIVECTL_KEY64("SE64_TURN_MAINWAIT_QUANTUM",SE64_LIVECTL_K_TURN_MAINWAIT_QUANTUM)
 SE64_LIVECTL_KEY64("SE64_CORE_PLAN",SE64_LIVECTL_K_CORE_PLAN)
 SE64_LIVECTL_KEY64("SE64_PERF_S",SE64_LIVECTL_K_PERF_S)
 SE64_LIVECTL_KEY64("SE64_WATCH_S",SE64_LIVECTL_K_WATCH_S)
 SE64_LIVECTL_KEY64("SE64_SYNC_WAKE_ONE",SE64_LIVECTL_K_SYNC_WAKE_ONE)
 SE64_LIVECTL_KEY64("SE64_LANE_IMPORTS",SE64_LIVECTL_K_LANE_IMPORTS)
 SE64_LIVECTL_KEY64("SE64_LANE_V3",SE64_LIVECTL_K_LANE_V3)
 SE64_LIVECTL_KEY64("SE64_LANE_D3D11",SE64_LIVECTL_K_LANE_D3D11)
 SE64_LIVECTL_KEY64("SE64_LANE_STATS",SE64_LIVECTL_K_LANE_STATS)
 SE64_LIVECTL_KEY64("SE64_SLEEP0_BACKOFF",SE64_LIVECTL_K_SLEEP0_BACKOFF)
 SE64_LIVECTL_KEY64("SE64_LANE_D3D11_MAP",SE64_LIVECTL_K_LANE_D3D11_MAP)
 SE64_LIVECTL_KEY64("SE64_STT_BACKOFF",SE64_LIVECTL_K_STT_BACKOFF)
 SE64_LIVECTL_KEY64("SE64_TURN_PREEMPT_FIRST",SE64_LIVECTL_K_TURN_PREEMPT_FIRST)
#undef SE64_LIVECTL_KEY64
 return -1;
}
/* Well-known keys that are recognized but never switchable live. */
static inline int se64_livectl_refused_key_reason64(const char*k,size_t n){
#define SE64_LIVECTL_REF64(lit,reason) if(n==sizeof(lit)-1&&!memcmp(k,lit,sizeof(lit)-1))return reason;
 SE64_LIVECTL_REF64("SE64_PARALLEL_EPOCH",SE64_LIVECTL_R_REFUSED_ADMISSION)
 SE64_LIVECTL_REF64("SE64_PARALLEL_THREADS",SE64_LIVECTL_R_REFUSED_ADMISSION)
 SE64_LIVECTL_REF64("SE64_PARALLEL_IMPORTS",SE64_LIVECTL_R_REFUSED_ADMISSION)
 SE64_LIVECTL_REF64("SE64_PARALLEL_DISPATCH",SE64_LIVECTL_R_REFUSED_ADMISSION)
 SE64_LIVECTL_REF64("SE64_SPINWAIT_YIELD",SE64_LIVECTL_R_REFUSED_ADMISSION)
 SE64_LIVECTL_REF64("SE64_TURN_PRIORITY",SE64_LIVECTL_R_REFUSED_ADMISSION)
 SE64_LIVECTL_REF64("SE64_D3D11_PERMANENT_WINDOWS",SE64_LIVECTL_R_REFUSED_PW)
 SE64_LIVECTL_REF64("SE64_LIVECTL",SE64_LIVECTL_R_REFUSED_BOOT)
 SE64_LIVECTL_REF64("SE64_LIVECTL_FILE",SE64_LIVECTL_R_REFUSED_BOOT)
#undef SE64_LIVECTL_REF64
 return 0;
}
static inline size_t se64_livectl_trim64(const char*s,size_t n){
 while(n&&(s[0]==' '||s[0]=='\t')){++s;--n;}
 while(n&&(s[n-1]==' '||s[n-1]=='\t'))--n;
 return n;
}
/* Strict unsigned decimal: full match, value in 1..limit. */
static inline int se64_livectl_dec64(const char*v,size_t n,uint64_t limit,uint64_t*out){
 if(!n||n>20)return 0;
 uint64_t x=0;
 for(size_t i=0;i<n;++i){if(v[i]<'0'||v[i]>'9')return 0;x=x*10u+(uint64_t)(v[i]-'0');if(x>limit)return 0;}
 if(!x)return 0;
 *out=x;return 1;
}
/* Returns 1 = usable request (out->have_seq set); 0 = whole-file reject
 * (reason recorded in out->rejects[0]). Line-level problems are recorded but
 * never abort the rest of the file. */
static inline int se64_livectl_parse64(const char*buf,size_t len,Se64LivectlReq64*out){
 memset(out,0,sizeof*out);
 if(!buf||len>SE64_LIVECTL_MAX64){se64_livectl_note_reject64(out,"-",SE64_LIVECTL_R_TOO_LONG,0);return 0;}
 if(!len||buf[len-1]!='\n'){
  /* empty (no seq could exist) or torn (no terminating newline: the writer
   * may be mid-write) - the whole file is skipped either way */
  se64_livectl_note_reject64(out,"file",len?SE64_LIVECTL_R_TORN_TAIL:SE64_LIVECTL_R_MISSING_SEQ,0);
  return 0;
 }
 uint32_t seen[(SE64_LIVECTL_K_COUNT+31)/32]={0};
 char key[SE64_LIVECTL_MAXTEXT64];
 size_t i=0;
 while(i<len){
  const char*line=buf+i;const char*nl=memchr(line,'\n',len-i);size_t ll=nl?(size_t)(nl-line):len-i;
  i+=ll+1;
  size_t lltrim=se64_livectl_trim64(line,ll);
  if(!lltrim||line[0]=='#')continue; /* blank or comment */
  const char*eq=memchr(line,'=',lltrim);
  size_t klen=eq?(size_t)(eq-line):lltrim;
  klen=se64_livectl_trim64(line,klen);
  const char*val=eq?eq+1:line;
  size_t vlen=eq?se64_livectl_trim64(val,(size_t)((line+lltrim)-val)):0;
  if(!klen||klen>=sizeof key){se64_livectl_note_reject64(out,"-",SE64_LIVECTL_R_BAD_VALUE,0);continue;}
  memcpy(key,line,klen);key[klen]=0;
  int id=se64_livectl_key_of64(key,klen);
  if(id<0){
   int refused=se64_livectl_refused_key_reason64(key,klen);
   se64_livectl_note_reject64(out,key,refused?refused:SE64_LIVECTL_R_UNKNOWN_KEY,0);
   continue;
  }
  if(seen[id>>5]&(1u<<(id&31))){se64_livectl_note_reject64(out,key,SE64_LIVECTL_R_DUP_KEY,0);continue;}
  /* stage the key only AFTER its value validates */
  int bad=0;
  switch(id){
  case SE64_LIVECTL_K_SEQ:{
   uint64_t v;if(!se64_livectl_dec64(val,vlen,UINT64_MAX,&v))bad=1;else{out->seq=v;out->have_seq=1;}
   break;}
  case SE64_LIVECTL_K_TURN_POLICY:
   if(vlen==4&&!memcmp(val,"fifo",4)){out->policy=0;out->have_policy=1;}
   else if(vlen==10&&!memcmp(val,"main-first",10)){out->policy=3;out->have_policy=1;}
   else bad=1; /* main-v1/main-v1-ab are boot-only alternating diagnostics */
   break;
  case SE64_LIVECTL_K_TURN_QUANTUM:{
   uint64_t v;if(!se64_livectl_dec64(val,vlen,UINT64_C(1)<<30,&v)||v<1024)bad=1;else{out->quantum=v;out->have_quantum=1;}
   break;}
  case SE64_LIVECTL_K_TURN_WORKER_QUANTUM:{
   uint64_t v;if(!se64_livectl_dec64(val,vlen,UINT64_C(1)<<30,&v)||v<1024)bad=1;else{out->worker_quantum=v;out->have_worker_quantum=1;}
   break;}
  case SE64_LIVECTL_K_TURN_MAINWAIT_QUANTUM:{
   uint64_t v;if(!se64_livectl_dec64(val,vlen,UINT64_C(1)<<30,&v)||v<1024)bad=1;else{out->mainwait_quantum=v;out->have_mainwait_quantum=1;}
   break;}
  case SE64_LIVECTL_K_CORE_PLAN:
   if(!vlen||vlen>=SE64_LIVECTL_MAXTEXT64)bad=1;
   else{for(size_t c=0;c<vlen;++c)if((unsigned char)val[c]<0x20||(unsigned char)val[c]>0x7e||val[c]=='='){bad=1;break;}}
   if(!bad){memcpy(out->core_plan,val,vlen);out->core_plan[vlen]=0;out->have_core_plan=1;}
   break;
  case SE64_LIVECTL_K_PERF_S:{
   uint64_t v;if(!se64_livectl_dec64(val,vlen,86400,&v))bad=1;else{out->perf_s=(unsigned)v;out->have_perf_s=1;}
   break;}
  case SE64_LIVECTL_K_WATCH_S:{
   uint64_t v;if(!se64_livectl_dec64(val,vlen,86400,&v))bad=1;else{out->watch_s=(unsigned)v;out->have_watch_s=1;}
   break;}
  default:{ /* switches: exactly 0|1 */
   int sw=se64_livectl_switch_of_key64(id);
   if(sw<0||vlen!=1||(val[0]!='0'&&val[0]!='1'))bad=1;
   else{uint64_t bit=UINT64_C(1)<<sw;out->switch_mask|=bit;if(val[0]=='1')out->switch_val|=bit;}
   break;}
  }
  if(bad)se64_livectl_note_reject64(out,key,SE64_LIVECTL_R_BAD_VALUE,0);
  else seen[id>>5]|=1u<<(id&31);
 }
 if(!out->have_seq){se64_livectl_note_reject64(out,"seq",SE64_LIVECTL_R_MISSING_SEQ,0);return 0;}
 out->now_ns=se64_livectl_now_ns64();
 return 1;
}

/* ---- apply (never takes the guest turn) ------------------------------------ */
static inline int*se64_livectl_switch_slot64(int sw){
 switch(sw){
  case 0:return &se64_livectl_wake_one64;
  case 1:return &se64_livectl_lane_imports64;
  case 2:return &se64_livectl_lane_v364;
  case 3:return &se64_livectl_lane_d3d1164;
  case 4:return &se64_livectl_lane_stats64;
  case 5:return &se64_livectl_sleep0_backoff64;
  case 6:return &se64_livectl_lane_d3d11_map64;
  case 7:return &se64_livectl_d3d11_pw64; /* apply-forced only, no ctl key */
  case 8:return &se64_livectl_stt_backoff64;
  case 9:return &se64_livectl_preempt_first64;
  default:return 0;}
}
/* Log rejects: parse-time lines carry no seq (the file may have none), apply-
 * time lines do. only_apply selects which half is printed. */
static inline void se64_livectl_log_rejects64(const Se64LivectlReq64*req,int only_apply){
 char line[200];
 for(unsigned i=0;i<req->n_rejects;++i){
  if(!!req->rejects[i].at_apply!=!!only_apply)continue;
  if(req->rejects[i].at_apply&&req->have_seq)
   snprintf(line,sizeof line,"se64_livectl reject seq=%" PRIu64 " key=%s reason=%s",req->seq,req->rejects[i].key,se64_livectl_reason_name64(req->rejects[i].reason));
  else
   snprintf(line,sizeof line,"se64_livectl reject key=%s reason=%s",req->rejects[i].key,se64_livectl_reason_name64(req->rejects[i].reason));
  se64_livectl_log64(line);
 }
}
static size_t se64_livectl_append_kv64(char*buf,size_t cap,size_t at,const char*key,const char*value){
 int w=snprintf(buf+at,cap-at,"%s%s=%s",at?" ":"",key,value);
 if(w<0||(size_t)w>=cap-at)return at;
 return at+(size_t)w;
}
/* Apply one parsed request to the live context (see the two atomic groups).
 * Returns the number of keys that took effect; the marker is logged once when
 * that count is nonzero. */
static inline int se64_livectl_apply64(Se64LivectlCtx64*ctx,Se64LivectlReq64*req){
 char marker[SE64_LIVECTL_MARKER_MAX64];
 char val[SE64_LIVECTL_MAXTEXT64];
 int n_applied=0;
 uint64_t presents=__atomic_load_n(&se64_perf_counters.presents,__ATOMIC_RELAXED);
 req->now_ns=se64_livectl_now_ns64();
 size_t at=(size_t)snprintf(marker,sizeof marker,"se64_livectl apply seq=%" PRIu64 " now_ns=%" PRIu64 " presents=%" PRIu64,req->seq,req->now_ns,presents);
 /* group 1: turn knobs (policy/quanta) - one admission-queue section (inside
  * se_execution_live_update64, which also broadcasts served on policy flips) */
 if(req->have_policy||req->have_worker_quantum||req->have_mainwait_quantum||req->have_quantum){
  if(!ctx->exec){ /* one reject per present key, each naming itself */
   if(req->have_policy)se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_POLICY),SE64_LIVECTL_R_SAMPLER_REFUSED,1);
   if(req->have_quantum)se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_QUANTUM),SE64_LIVECTL_R_SAMPLER_REFUSED,1);
   if(req->have_worker_quantum)se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_WORKER_QUANTUM),SE64_LIVECTL_R_SAMPLER_REFUSED,1);
   if(req->have_mainwait_quantum)se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_MAINWAIT_QUANTUM),SE64_LIVECTL_R_SAMPLER_REFUSED,1);
  }
  else if(!se_execution_live_update64(ctx->exec,
    req->have_policy,req->policy,
    req->have_worker_quantum,req->worker_quantum,
    req->have_mainwait_quantum,req->mainwait_quantum,
    req->have_quantum,req->quantum)){
   if(req->have_policy){
    at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_POLICY),req->policy?"main-first":"fifo");++n_applied;}
   if(req->have_quantum){
    snprintf(val,sizeof val,"%" PRIu64,req->quantum);
    at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_QUANTUM),val);++n_applied;}
   /* the marker reports what took effect: the waiting slice is clamped down
    * to the worker slice by live_update, so print the stored values */
   if(req->have_worker_quantum){
    snprintf(val,sizeof val,"%" PRIu64,__atomic_load_n(&ctx->exec->worker_quantum,__ATOMIC_RELAXED));
    at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_WORKER_QUANTUM),val);++n_applied;}
   if(req->have_mainwait_quantum){
    snprintf(val,sizeof val,"%" PRIu64,__atomic_load_n(&ctx->exec->mainwait_quantum,__ATOMIC_RELAXED));
    at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(SE64_LIVECTL_K_TURN_MAINWAIT_QUANTUM),val);++n_applied;}
  }
 }
 /* group 2: per-call lane switch overrides - one admission-queue section */
 if(req->switch_mask){
  if(!ctx->exec){ /* one reject per present switch, each naming itself */
   for(int k=SE64_LIVECTL_K_SYNC_WAKE_ONE;k<SE64_LIVECTL_K_COUNT;++k){
    int sw=se64_livectl_switch_of_key64(k);
    if(sw<0)continue;
    uint64_t bit=UINT64_C(1)<<sw;
    if(!(req->switch_mask&bit))continue;
    se64_livectl_note_reject64(req,se64_livectl_key_name64(k),SE64_LIVECTL_R_SAMPLER_REFUSED,1);
   }
  }
  else if(!pthread_mutex_lock(&ctx->exec->queue)){
   for(int k=SE64_LIVECTL_K_SYNC_WAKE_ONE;k<SE64_LIVECTL_K_COUNT;++k){
    int sw=se64_livectl_switch_of_key64(k);
    uint64_t bit=UINT64_C(1)<<sw;
    if(sw<0||!(req->switch_mask&bit))continue;
    int on=(int)((req->switch_val&bit)!=0);
    se64_livectl_switch_store64(se64_livectl_switch_slot64(sw),on);
    snprintf(val,sizeof val,"%d",on);
    at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(k),val);
    ++n_applied;
   }
   /* SE64_LANE_D3D11_MAP=1 forces the permanent-window profile on, mirroring
    * the env gate derivation; like the env profile it can only be forced ON
    * (windows appended under it keep that lifetime for the rest of the run). */
   if((req->switch_mask&(UINT64_C(1)<<6))&&(req->switch_val&(UINT64_C(1)<<6)))
    se64_livectl_switch_store64(se64_livectl_switch_slot64(7),1);
   pthread_mutex_unlock(&ctx->exec->queue);
  }
 }
 /* perf sampler (racy read-only; a LATE start needs the boot pointers) */
 if(req->have_perf_s){
  if(se64_perf_apply_period64(ctx->main_cpu,ctx->threads,ctx->exec,req->perf_s)){
   snprintf(val,sizeof val,"%u",req->perf_s);
   at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(SE64_LIVECTL_K_PERF_S),val);++n_applied;
  }else se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_PERF_S),SE64_LIVECTL_R_SAMPLER_REFUSED,1);
 }
 /* watchdog (same racy read-only model) */
 if(req->have_watch_s){
  if(se64_watch_apply_period64(ctx->main_cpu,ctx->threads,ctx->win,req->watch_s)){
   snprintf(val,sizeof val,"%u",req->watch_s);
   at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(SE64_LIVECTL_K_WATCH_S),val);++n_applied;
  }else se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_WATCH_S),SE64_LIVECTL_R_SAMPLER_REFUSED,1);
 }
 /* core plan: swap the masks of the REGISTERED threads (boot-enabled only) */
 if(req->have_core_plan){
  unsigned placed=0;
  int rc=se_core_replan64(req->core_plan,0,&placed);
  if(!rc){
   at=se64_livectl_append_kv64(marker,sizeof marker,at,se64_livectl_key_name64(SE64_LIVECTL_K_CORE_PLAN),req->core_plan);++n_applied;
  }else if(rc==EACCES)
   se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_CORE_PLAN),SE64_LIVECTL_R_CORE_EACCES,1);
  else
   se64_livectl_note_reject64(req,se64_livectl_key_name64(SE64_LIVECTL_K_CORE_PLAN),SE64_LIVECTL_R_CORE_BAD_PLAN,1);
 }
 if(n_applied){
  se64_livectl_log64(marker);
  ++ctx->applied;
 }
 se64_livectl_log_rejects64(req,1);
 return n_applied;
}

/* ---- poll ------------------------------------------------------------------ */
/* Rate-limited (>= 60 s apart, one shared window) I/O failure line for a poll
 * target that EXISTS but cannot be read. ENOENT stays silent: an absent file
 * is the normal unarmed state (zero behaviour change). key is "file" for the
 * primary target and "file_alt" for the secondary one. */
static inline void se64_livectl_note_ioerr64(Se64LivectlCtx64*ctx,const char*key,const char*what,int err){
 uint64_t now=se64_livectl_now_ns64();
 if(ctx->ioerr_last_ns&&now-ctx->ioerr_last_ns<UINT64_C(60000000000))return;
 ctx->ioerr_last_ns=now;
 char line[160];
 snprintf(line,sizeof line,"se64_livectl reject key=%s reason=%s_errno_%d",key,what,err>0?err:0);
 se64_livectl_log64(line);
}
/* One poll of one target. Returns: 1 = applied (marker logged), 2 = rejected/
 * logged only (whole-file reject or stale seq), 0 = nothing new (no file,
 * unreadable file, transient error, or byte-identical content already
 * processed). *last_hash is this target's content dedupe slot. */
static inline int se64_livectl_poll_file64(Se64LivectlCtx64*ctx,const char*path,int is_alt,uint64_t*last_hash){
 int fd=open(path,O_RDONLY);
 if(fd<0){
  if(errno!=ENOENT) /* exists (or traversal-blocked) but unreadable: visible */
   se64_livectl_note_ioerr64(ctx,is_alt?"file_alt":"file","open",errno);
  return 0; /* absent: silent, zero behaviour change */
 }
 size_t total=0;ssize_t n=0;
 int too_long=0;
 while((n=read(fd,ctx->buf+total,SE64_LIVECTL_MAX64+1-total))>0){
  total+=(size_t)n;
  if(total>SE64_LIVECTL_MAX64){too_long=1;break;}
 }
 int read_errno=n<0?errno:0;
 close(fd);
 if(read_errno&&!too_long){
  se64_livectl_note_ioerr64(ctx,is_alt?"file_alt":"file","read",read_errno);
  return 0; /* transient read error (next poll retries) */
 }
 if(too_long){
  char line[128];
  snprintf(line,sizeof line,"se64_livectl reject key=- reason=%s",se64_livectl_reason_name64(SE64_LIVECTL_R_TOO_LONG));
  se64_livectl_log64(line);
  return 2;
 }
 ctx->size=total;ctx->buf[total]=0;
 uint64_t hash=se64_livectl_fnv64(ctx->buf,ctx->size);
 if(hash==*last_hash)return 0; /* already fully processed on this target */
 *last_hash=hash;
 Se64LivectlReq64 req;
 int usable=se64_livectl_parse64(ctx->buf,ctx->size,&req);
 if(!usable){ /* whole-file reject: missing seq / torn tail / too long */
  se64_livectl_log_rejects64(&req,0);
  return 2;
 }
 if(req.seq<=ctx->last_seq){ /* stale: considered, rejected, never reapplied */
  char line[128];
  snprintf(line,sizeof line,"se64_livectl reject key=seq reason=%s",se64_livectl_reason_name64(SE64_LIVECTL_R_STALE_SEQ));
  se64_livectl_log64(line);
  return 2;
 }
 unsigned parse_rejects=req.n_rejects;
 int n_applied=se64_livectl_apply64(ctx,&req);
 /* parse-time rejects of a fresh applied content are logged after (and in
  * addition to) what apply already logged; the seq is consumed either way */
 if(req.n_rejects>parse_rejects)req.n_rejects=parse_rejects; /* apply's own rejects already printed by apply */
 if(req.n_rejects)se64_livectl_log_rejects64(&req,0);
 ctx->last_seq=req.seq;
 return n_applied?1:2;
}
/* Poll cycle: primary target first; the secondary (device run-dir) target is
 * only consulted when the primary had nothing new. Returns the primary's code
 * when nonzero, else the secondary's. */
static inline int se64_livectl_poll_once64(Se64LivectlCtx64*ctx){
 int r=se64_livectl_poll_file64(ctx,ctx->path,0,&ctx->last_content_hash);
 if(!r&&ctx->path2[0])r=se64_livectl_poll_file64(ctx,ctx->path2,1,&ctx->last_content_hash2);
 ++ctx->polls;
 return r;
}
static void*se64_livectl_poller64(void*arg){
 Se64LivectlCtx64*ctx=arg;
 for(;;){
  struct timespec ts={SE64_LIVECTL_POLL_S,0};
  nanosleep(&ts,0);
  (void)se64_livectl_poll_once64(ctx);
  /* Liveness proof: one line at most every 60 s (the first on the first
   * completed cycle) so a device log shows the poller running even while
   * no control file exists. */
  uint64_t now=se64_livectl_now_ns64();
  if(!ctx->alive_last_ns||now-ctx->alive_last_ns>=UINT64_C(60000000000)){
   ctx->alive_last_ns=now;
   char line[160];
   snprintf(line,sizeof line,"se64_livectl alive polls=%" PRIu64 " applied=%" PRIu64,ctx->polls,ctx->applied);
   se64_livectl_log64(line);
  }
  se64_log_tick64(); /* SE64_QUIET_LOG=1: 2 s cadence drain of the bounded stderr sink (drvlog64.h); no-op when not quiet */
 }
 return 0;
}
/* Boot entry (driver main-continuation phase, after se64_perf_start64):
 * opt-in SE64_LIVECTL=1 plus SE64_LIVECTL_FILE=<path> (the Android shell
 * setenvs the app-private primary path unconditionally). SE64_LIVECTL_FILE_ALT
 * optionally names a SECOND poll target (the device run-dir path, also
 * app-derived): it is only consulted while the primary has nothing new, which
 * keeps the published tmp+mv push procedure working. Without the arm env no
 * thread is created and nothing changes. Returns 1 once the poller runs. */
static inline int se64_livectl_start64(const SeCpu*main_cpu,SeGuestThreads*threads,SeExecution*exec,SeWin*win,SeEvents*events,SeSemaphores*sems){
 const char*enable=getenv("SE64_LIVECTL");
 if(!enable||enable[0]!='1'||enable[1])return 0;
 const char*path=getenv("SE64_LIVECTL_FILE");
 if(!path||!*path||strlen(path)>=sizeof se64_livectl_ctx64.path)return 0;
 const char*alt=getenv("SE64_LIVECTL_FILE_ALT");
 Se64LivectlCtx64*ctx=&se64_livectl_ctx64;
 if(ctx->poller_started)return 1; /* one poller per process */
 ctx->main_cpu=main_cpu;ctx->threads=threads;ctx->exec=exec;ctx->win=win;
 ctx->events=events;ctx->sems=sems;
 snprintf(ctx->path,sizeof ctx->path,"%s",path);
 if(alt&&*alt&&strlen(alt)<sizeof ctx->path2&&strcmp(alt,path))
  snprintf(ctx->path2,sizeof ctx->path2,"%s",alt);
 pthread_attr_t a;pthread_t th;
 if(pthread_attr_init(&a))return 0;
 pthread_attr_setdetachstate(&a,PTHREAD_CREATE_DETACHED);
 int rc=pthread_create(&th,&a,se64_livectl_poller64,ctx);
 pthread_attr_destroy(&a);
 if(rc)return 0;
 ctx->poller_started=1;
 char line[600];
 int at=snprintf(line,sizeof line,"se64_livectl start path=%.255s period_s=%d",ctx->path,SE64_LIVECTL_POLL_S);
 if(ctx->path2[0]&&at>0&&(size_t)at<sizeof line)
  snprintf(line+at,sizeof line-(size_t)at," alt_path=%.255s",ctx->path2);
 se64_livectl_log64(line);
 return 1;
}
#endif
