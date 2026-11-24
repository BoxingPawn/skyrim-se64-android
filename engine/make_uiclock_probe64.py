#!/usr/bin/env python3
"""Lift only the observed original UI QPC wrapper into a private HOST probe.

The output contains original-derived code: keep it private, outside tool Git.
This does not start the game, load a SWF or measure ActionScript/frame work.
"""
import argparse
import hashlib
import json
from pathlib import Path

from pe64 import Image
from lift import Function

IMAGE_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
TARGET = 0x140ccfad0
QPC_IAT = 0x1417502d0

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "perf_counter64.h"
#include "original-ui-wrapper.c"
#define require(x) do{if(!(x)){fprintf(stderr,"original_ui_clock line%d: %s\n",__LINE__,#x);abort();}}while(0)
static SeAdvancingCounter64 counter={.gate=PTHREAD_MUTEX_INITIALIZER};
static uint64_t imports;
static uint64_t monotonic_ns(void){struct timespec t;require(!clock_gettime(CLOCK_MONOTONIC,&t));return (uint64_t)t.tv_sec*1000000000+(uint64_t)t.tv_nsec;}
static int dispatch(SeCpu*c,uint64_t target){
 require(target==UINT64_C(0x70010003b0));++imports;
 uint64_t value;require(!se_advancing_counter64(&counter,SE_PERF_DECLARED_UPTIME64,&value));
 return se_kernel_perf_import64(c,value);
}
static void one(unsigned sleep_ms){
 uint8_t stack[512]={0};uint64_t qpc_thunk=UINT64_C(0x70010003b0);
 const uint64_t base=UINT64_C(0x300000000),ret=UINT64_C(0x7002000010);
 SeRegion regions[]={{base,sizeof stack,stack,1},{UINT64_C(0x1417502d0),8,(uint8_t*)&qpc_thunk,0}};
 SeCpu c={.regions=regions,.region_count=2,.step_limit=UINT64_MAX,.call_limit=64,.dispatch=dispatch,.mxcsr=0x1f80};
 uint64_t start_lo=monotonic_ns(),first=0,last=0,calls=0,start_hi=0;
 do{
  c.r[4]=base+264;se_store(&c,c.r[4],ret,8);require(!c.error);
  require(!se_f_140ccfad0(&c)&&c.rip==ret&&c.r[4]==base+272);
  if(!calls){first=c.r[0];start_hi=monotonic_ns();}last=c.r[0];++calls;
  if(sleep_ms){struct timespec delay={0,(long)sleep_ms*1000000};nanosleep(&delay,NULL);}
 }while(monotonic_ns()-start_hi<UINT64_C(300000000));
 uint64_t end_lo=monotonic_ns();
 c.r[4]=base+264;se_store(&c,c.r[4],ret,8);require(!se_f_140ccfad0(&c));last=c.r[0];++calls;
 uint64_t end_hi=monotonic_ns(),elapsed=last-first;
 require(elapsed+UINT64_C(2000000)>=end_lo-start_hi&&elapsed<=end_hi-start_lo+UINT64_C(2000000));
 require(c.steps==calls*7&&imports==calls);
 printf("{\"original_ui_clock\":\"PASS\",\"target\":\"0x140ccfad0\",\"clock\":\"QueryPerformanceCounter\",\"qpc_frequency\":%llu,\"sleep_between_polls_ms\":%u,\"polls\":%llu,\"guest_steps\":%llu,\"wall_ns\":%llu,\"qpc_delta\":%llu,\"first_qpc\":%llu,\"last_qpc\":%llu,\"AS_frame_measurement\":false}\n",
 (unsigned long long)SE_PERF_FREQUENCY64,sleep_ms,(unsigned long long)calls,(unsigned long long)c.steps,
 (unsigned long long)(end_hi-start_lo),(unsigned long long)elapsed,(unsigned long long)first,(unsigned long long)last);
 imports=0;
}
int main(void){one(0);one(1);return 0;}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, required=True)
    parser.add_argument('--private-output', type=Path, required=True)
    args = parser.parse_args()
    image = Image(args.image)
    if image.sha256 != IMAGE_SHA:
        raise ValueError('probe belongs to the pinned GOG image')
    symbol = next((s['name'] for dll in image.imports() for s in dll['symbols']
                   if int(s['iat'], 16) == QPC_IAT), None)
    if symbol != 'QueryPerformanceCounter':
        raise ValueError('original wrapper IAT must resolve to QPC')
    function = Function(image, TARGET, 0x140ccfaf2, max_instructions=16,
                        max_span=64, allow_calls=True, allow_indirect_calls=True)
    if function.untranslated or len(function.instructions) != 7:
        raise ValueError('unexpected original timer wrapper')
    out = args.private_output
    out.mkdir(mode=0o700, parents=True, exist_ok=True)
    body = function.emit()
    (out / 'original-ui-wrapper.c').write_text(body)
    (out / 'probe.c').write_text(HARNESS)
    proof = {'original_image_sha256': image.sha256, 'target': hex(TARGET),
             'QPC_IAT': hex(QPC_IAT), 'resolved_import': symbol,
             'instructions_per_call': len(function.instructions),
             'body_sha256': hashlib.sha256(body.encode()).hexdigest(),
             'full_game_run': False, 'AS_frame_measurement': False}
    (out / 'generation-proof.json').write_text(json.dumps(proof, indent=2) + '\n')
    print(json.dumps(proof))


if __name__ == '__main__':
    main()
