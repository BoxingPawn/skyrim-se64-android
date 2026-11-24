/* SE64 driver diagnostic log rate limiter (drvlog64.h).
 * Host-side stderr tracing only: it never touches guest memory, registers,
 * flags, MXCSR or LastError, so wiring a site cannot change guest-visible
 * behaviour. Policy per call site: log the first 8 calls, afterwards only
 * every power-of-two call (16, 32, ...), plus any call whose import status is
 * non-zero (failures and explicit stops stay fully visible). SE64_LOG_ALL set
 * to a non-empty value other than "0" restores full logging. The environment
 * is a startup profile: the value is resolved once (relaxed CAS publish, the
 * same pattern as se64_audio_trace_quiet64 below) instead of a live getenv on
 * every rate-limited call — the live lookup was 0.57% of the device process
 * (239 driver getenv call sites; the uncached copies execute per dispatch on
 * child_eh_dispatch_inner64 / dispatch / dispatch_all_inner64 paths).
 * Counters are 64-bit atomics, so concurrent host threads of one driver share
 * one exact count. */
#ifndef SE64_DRVLOG64_H
#define SE64_DRVLOG64_H
#include <stdint.h>
#include <stdlib.h>

typedef struct SeDrvLog64{uint64_t calls;} SeDrvLog64;

/* Resolved-once switch state (per including TU; the generated driver is one
 * TU). Production resolves each switch on its first use and never re-reads
 * the environment: these are startup-profile knobs, not live controls. */
static int se64_log_all_state64=-1;
static inline int se64_log_all64(void){
 int mode=__atomic_load_n(&se64_log_all_state64,__ATOMIC_ACQUIRE);
 if(mode<0){
  const char*e=getenv("SE64_LOG_ALL");
  int parsed=e&&e[0]&&(e[0]!='0'||e[1]),expected=-1;
  __atomic_compare_exchange_n(&se64_log_all_state64,&expected,parsed,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
  mode=__atomic_load_n(&se64_log_all_state64,__ATOMIC_ACQUIRE);
 }
 return mode;
}
/* Test-only: the HOST contracts setenv() mid-run to verify how every value
 * parses, so they reset the resolved-once state between arms. Production
 * code never calls this (and the linker drops it when unused). */
static inline void se64_log_all_reset64(void){
 __atomic_store_n(&se64_log_all_state64,-1,__ATOMIC_RELEASE);
}

static inline int se64_log_take64(SeDrvLog64*site,int status){
 uint64_t n=__atomic_add_fetch(&site->calls,1,__ATOMIC_RELAXED);
 if(se64_log_all64())return 1;
 if(status)return 1;
 if(n<=8)return 1;
 return (n&(n-1))==0;
}
/* Optional quiet XAudio diagnostic profile. This gate is only for stderr:
 * route the real import first and always retain every error/HRESULT failure.
 * Per-thunk counters keep initialization and each voice method observable.
 * Default preserves the historical unbounded XAudio trace. */
#define SE_AUDIO_TRACE_SITES64 64u
typedef struct {SeDrvLog64 sites[SE_AUDIO_TRACE_SITES64];} SeAudioTrace64;
static int se64_audio_trace_quiet_state64=-1;
static inline int se64_audio_trace_quiet64(void){
 int mode=__atomic_load_n(&se64_audio_trace_quiet_state64,__ATOMIC_ACQUIRE);
 if(mode<0){const char*v=getenv("SE64_QUIET_XAUDIO");int parsed=v&&v[0]=='1'&&v[1]=='\0',expected=-1;
  __atomic_compare_exchange_n(&se64_audio_trace_quiet_state64,&expected,parsed,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
  mode=__atomic_load_n(&se64_audio_trace_quiet_state64,__ATOMIC_ACQUIRE);}
 return mode;
}
/* Test-only reset hook (see se64_log_all_reset64). */
static inline void se64_audio_trace_quiet_reset64(void){
 __atomic_store_n(&se64_audio_trace_quiet_state64,-1,__ATOMIC_RELEASE);
}
static inline int se64_audio_trace_take64(SeAudioTrace64*trace,unsigned slot,int status,uint64_t result){
 if(!se64_audio_trace_quiet64()||slot>=SE_AUDIO_TRACE_SITES64)return 1;
 return se64_log_take64(&trace->sites[slot],status||!!((uint32_t)result&UINT32_C(0x80000000)));
}

/* ---- SE64_QUIET_LOG=1: the one quiet-log switch family (round21
 * se64-glm-quietlog) -----------------------------------------------
 * The Android play profile used to write ~600 unbuffered stderr lines/s
 * (74 KB/s onto FUSE storage, one write(2) per line from guest threads that
 * hold the guest turn: X3 in-world 402/s original_cosf + 213/s
 * child_import WaitForSingleObject + controller/window polls). One switch
 * covers both sides of that cost:
 *  - HOT PER-CALL PRINTS: sites routed through se64_hot_log_take64() (or
 *    se64_hot_bound_take64() for the legacy first-N counters) print their
 *    first 8 calls, then every power-of-two call, and ALWAYS every call
 *    with a non-zero import status (failures/stays fully visible).
 *    SE64_LOG_ALL=1 (resolved once per process, cache-once since input78)
 *    restores every call.
 *    Lines that are per-event diagnostics by design (watch, perf_*,
 *    d3d11_timing, se64_livectl, se64_fatalstop, stopdump64, boot banners)
 *    stay ungated and keep printing every time.
 *  - THE SINK: se64_log_buffer_init64() (driver main start) gives stderr
 *    one 64 KiB full buffer. se64_log_tick64() flushes it AT MOST once per
 *    second; it reads CLOCK_MONOTONIC once per EMITTED line, never per hot
 *    call, so the quiet fast path costs zero clock reads. se64_log_flush64()
 *    (an unconditional fflush) is the stop/abort/exit hook: every
 *    stop/fatal/dump path already ends in fflush(stderr) or calls it, so a
 *    stop line is never delayed by the buffer.
 * Default (unset or not exactly "1") keeps the driver byte- and
 * timing-identical: every line printed, stderr unbuffered. This is host
 * stderr only - no guest register, flag, memory, MXCSR or LastError effect.
 * State below is per translation unit (the generated driver is one TU). */
#include <stdio.h>
#include <time.h>
#define SE64_LOG_BUFFER_BYTES 65536u
#define SE64_LOG_FLUSH_NS UINT64_C(1000000000)
static int se64_quiet_log_state64=-1;
static inline int se64_quiet_log64(void){
 int v=__atomic_load_n(&se64_quiet_log_state64,__ATOMIC_ACQUIRE);
 if(v<0){const char*e=getenv("SE64_QUIET_LOG");int parsed=e&&e[0]=='1'&&!e[1];int expected=-1;
  __atomic_compare_exchange_n(&se64_quiet_log_state64,&expected,parsed,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
  v=__atomic_load_n(&se64_quiet_log_state64,__ATOMIC_ACQUIRE);}
 return v;
}
/* Test-only reset hook (see se64_log_all_reset64). */
static inline void se64_quiet_log_reset64(void){
 __atomic_store_n(&se64_quiet_log_state64,-1,__ATOMIC_RELEASE);
}
/* Hot-site gate. Default: every call (unchanged). Quiet: the rate limiter. */
static inline int se64_hot_log_take64(SeDrvLog64*site,int status){
 if(!se64_quiet_log64())return 1;
 return se64_log_take64(site,status);
}
/* Legacy "first N calls" counter -> same gate: the default arm reproduces
 * the historical bounded behaviour exactly (counter shared with the old
 * code), the quiet arm uses the rate limiter. */
static inline int se64_hot_bound_take64(SeDrvLog64*site,unsigned*legacy,unsigned limit,int status){
 if(!se64_quiet_log64())return (*legacy)++<limit;
 return se64_log_take64(site,status);
}
/* Composite for sites that already had their own quiet switch with a first-N
 * bound (e.g. SE64_QUIET_D3D11): legacy flag set -> the historical
 * first-N + every-error behaviour (counter untouched on error, exactly as
 * before); both flags unset -> print every call; only SE64_QUIET_LOG -> the
 * shared rate limiter. */
static inline int se64_quiet_bound_take64(SeDrvLog64*site,uint64_t*legacy,uint64_t limit,int status,int legacy_quiet){
 if(legacy_quiet)return status||(*legacy)++<limit;
 if(!se64_quiet_log64())return 1;
 return se64_log_take64(site,status);
}
static inline uint64_t se64_log_now_ns64(void){struct timespec ts;if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;return (uint64_t)ts.tv_sec*UINT64_C(1000000000)+(uint64_t)ts.tv_nsec;}
/* Stop/abort/exit hook: everything buffered so far reaches the sink now. */
static inline void se64_log_flush64(void){fflush(stderr);}
/* Called right after a line was emitted (and from the periodic tickers):
 * flush when the last flush is >= 1 s old. One clock read per call, and it
 * is only called when a line was actually written or on ticker cadence. */
static inline void se64_log_tick64(void){
 if(!se64_quiet_log64())return;
 static uint64_t last_flush_ns64;
 uint64_t now=se64_log_now_ns64();
 if(!last_flush_ns64||now<last_flush_ns64||now-last_flush_ns64>=SE64_LOG_FLUSH_NS){last_flush_ns64=now;fflush(stderr);}
}
/* Driver boot hook (generated main, before guest threads exist): 64 KiB
 * full buffer + a final flush at process exit (covers the ordinary return
 * from main; _exit() capture paths flush explicitly). */
static inline void se64_log_buffer_init64(void){
 if(!se64_quiet_log64())return;
 static char se64_log_buffer64[SE64_LOG_BUFFER_BYTES];
 setvbuf(stderr,se64_log_buffer64,_IOFBF,SE64_LOG_BUFFER_BYTES);
 atexit(se64_log_flush64);
}
#endif
