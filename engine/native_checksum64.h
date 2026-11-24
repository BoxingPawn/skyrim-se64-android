/* Optional exact-boundary acceleration of pinned library loops. The original
 * parsing/prologue/epilogue and all fallback instructions remain translated.
 * No import replacement, stream-state ABI assumption, or runtime.h change. */
#ifndef SE64_NATIVE_CHECKSUM64_H
#define SE64_NATIVE_CHECKSUM64_H
#include "execution_state64.h"
#include "nativelib_copy64.h"
#include <stdlib.h>
#ifndef SE64_NATIVE_CHECKSUM_DEFAULT64
#define SE64_NATIVE_CHECKSUM_DEFAULT64 0
#endif
#if SE64_NATIVE_CHECKSUM_DEFAULT64 != 0 && SE64_NATIVE_CHECKSUM_DEFAULT64 != 1
#error "native checksum default must be 0 or 1"
#endif
#ifndef SE64_NATIVE_CHECKSUM_DIAGNOSTICS
#define SE64_NATIVE_CHECKSUM_DIAGNOSTICS 0
#endif
#if SE64_NATIVE_CHECKSUM_DIAGNOSTICS
#include <stdio.h>
static uint64_t se_checksum_hits64[3],se_checksum_bytes64[3];
static inline void se_checksum_event64(unsigned kind,size_t bytes,uint64_t pc){
 uint64_t n=__atomic_fetch_add(&se_checksum_hits64[kind],1,__ATOMIC_RELAXED);
 __atomic_fetch_add(&se_checksum_bytes64[kind],bytes,__ATOMIC_RELAXED);
 if(!n)fprintf(stderr,"native_checksum_first64 kind=%u bytes=%zu branch=0x%llx\n",kind,bytes,(unsigned long long)pc);
}
static __attribute__((destructor)) void se_checksum_report64(void){
 for(unsigned i=0;i<3;++i){
  uint64_t hits=__atomic_load_n(&se_checksum_hits64[i],__ATOMIC_RELAXED);
  uint64_t bytes=__atomic_load_n(&se_checksum_bytes64[i],__ATOMIC_RELAXED);
  if(hits)fprintf(stderr,"native_checksum_total64 kind=%u hits=%llu bytes=%llu\n",i,(unsigned long long)hits,(unsigned long long)bytes);
 }
}
#else
static inline void se_checksum_event64(unsigned kind,size_t bytes,uint64_t pc){(void)kind;(void)bytes;(void)pc;}
#endif
extern int se_execution_safepoint_dispatch64(SeCpu*) __attribute__((weak));

/* This profile is serial only. Preflight an upper bound, strictly before any
 * scheduler yield. Unknown hooks, observers and near limits retain the lift. */
static inline uint64_t se_checksum_capacity64(SeCpu*c,uint64_t count,uint64_t unit){
    if(!count||!unit||c->error||c->steps>c->step_limit)return 0;
    SeShadowPlatform64*s=se_shadow_platform64(c);
    if(s&&(s->observer||s->trace))return 0;
    uint64_t capacity=(c->step_limit-c->steps)/unit;
    if(c->safepoint){
        if(!se_execution_safepoint_dispatch64||c->safepoint!=se_execution_safepoint_dispatch64)return 0;
        SeExecutionTurn*t=(SeExecutionTurn*)c->execution_context;
        if(!t||t->parallel||!t->held||!t->quantum||t->next_yield<=c->steps)return 0;
        uint64_t turn_capacity=(t->next_yield-c->steps-1)/unit;
        if(turn_capacity<capacity)capacity=turn_capacity;
    }
    return count<capacity?count:capacity;
}
static inline int se_checksum_budget64(SeCpu*c,uint64_t count){return se_checksum_capacity64(c,count,1)==count;}
static inline int se_checksum_enabled64(void){
    static int enabled=-1;
    int n=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
    if(n<0){const char*s=getenv("SE64_NATIVE_CHECKSUM_LOOPS");n=s?!strcmp(s,"1"):SE64_NATIVE_CHECKSUM_DEFAULT64;__atomic_store_n(&enabled,n,__ATOMIC_RELAXED);}
    return n;
}
/* Exactly one atomic byte read per original byte, in original order. */
#if defined(__x86_64__)
#define SE_CHECKSUM_ORDER64 __ATOMIC_RELAXED
#else
#define SE_CHECKSUM_ORDER64 __ATOMIC_SEQ_CST
#endif
static inline uint8_t se_checksum_byte64(const uint8_t*p){return __atomic_load_n(p,SE_CHECKSUM_ORDER64);}
#undef SE_CHECKSUM_ORDER64

typedef struct {uint32_t value;unsigned steps;} SeChecksumCrcByte64;
/* Authored polynomial table, including the original data-dependent branch
 * instruction counts; generated from the standard reflected CRC polynomial. */
static const SeChecksumCrcByte64 se_checksum_crc_bytes64[256]={
    {UINT32_C(0x00000000),32},
    {UINT32_C(0x77073096),36},
    {UINT32_C(0xee0e612c),36},
    {UINT32_C(0x990951ba),40},
    {UINT32_C(0x076dc419),34},
    {UINT32_C(0x706af48f),38},
    {UINT32_C(0xe963a535),38},
    {UINT32_C(0x9e6495a3),42},
    {UINT32_C(0x0edb8832),34},
    {UINT32_C(0x79dcb8a4),38},
    {UINT32_C(0xe0d5e91e),38},
    {UINT32_C(0x97d2d988),42},
    {UINT32_C(0x09b64c2b),36},
    {UINT32_C(0x7eb17cbd),40},
    {UINT32_C(0xe7b82d07),40},
    {UINT32_C(0x90bf1d91),44},
    {UINT32_C(0x1db71064),34},
    {UINT32_C(0x6ab020f2),38},
    {UINT32_C(0xf3b97148),38},
    {UINT32_C(0x84be41de),42},
    {UINT32_C(0x1adad47d),36},
    {UINT32_C(0x6ddde4eb),40},
    {UINT32_C(0xf4d4b551),40},
    {UINT32_C(0x83d385c7),44},
    {UINT32_C(0x136c9856),36},
    {UINT32_C(0x646ba8c0),40},
    {UINT32_C(0xfd62f97a),40},
    {UINT32_C(0x8a65c9ec),44},
    {UINT32_C(0x14015c4f),38},
    {UINT32_C(0x63066cd9),42},
    {UINT32_C(0xfa0f3d63),42},
    {UINT32_C(0x8d080df5),46},
    {UINT32_C(0x3b6e20c8),34},
    {UINT32_C(0x4c69105e),38},
    {UINT32_C(0xd56041e4),38},
    {UINT32_C(0xa2677172),42},
    {UINT32_C(0x3c03e4d1),36},
    {UINT32_C(0x4b04d447),40},
    {UINT32_C(0xd20d85fd),40},
    {UINT32_C(0xa50ab56b),44},
    {UINT32_C(0x35b5a8fa),36},
    {UINT32_C(0x42b2986c),40},
    {UINT32_C(0xdbbbc9d6),40},
    {UINT32_C(0xacbcf940),44},
    {UINT32_C(0x32d86ce3),38},
    {UINT32_C(0x45df5c75),42},
    {UINT32_C(0xdcd60dcf),42},
    {UINT32_C(0xabd13d59),46},
    {UINT32_C(0x26d930ac),36},
    {UINT32_C(0x51de003a),40},
    {UINT32_C(0xc8d75180),40},
    {UINT32_C(0xbfd06116),44},
    {UINT32_C(0x21b4f4b5),38},
    {UINT32_C(0x56b3c423),42},
    {UINT32_C(0xcfba9599),42},
    {UINT32_C(0xb8bda50f),46},
    {UINT32_C(0x2802b89e),38},
    {UINT32_C(0x5f058808),42},
    {UINT32_C(0xc60cd9b2),42},
    {UINT32_C(0xb10be924),46},
    {UINT32_C(0x2f6f7c87),40},
    {UINT32_C(0x58684c11),44},
    {UINT32_C(0xc1611dab),44},
    {UINT32_C(0xb6662d3d),48},
    {UINT32_C(0x76dc4190),34},
    {UINT32_C(0x01db7106),34},
    {UINT32_C(0x98d220bc),38},
    {UINT32_C(0xefd5102a),38},
    {UINT32_C(0x71b18589),36},
    {UINT32_C(0x06b6b51f),36},
    {UINT32_C(0x9fbfe4a5),40},
    {UINT32_C(0xe8b8d433),40},
    {UINT32_C(0x7807c9a2),36},
    {UINT32_C(0x0f00f934),36},
    {UINT32_C(0x9609a88e),40},
    {UINT32_C(0xe10e9818),40},
    {UINT32_C(0x7f6a0dbb),38},
    {UINT32_C(0x086d3d2d),38},
    {UINT32_C(0x91646c97),42},
    {UINT32_C(0xe6635c01),42},
    {UINT32_C(0x6b6b51f4),36},
    {UINT32_C(0x1c6c6162),36},
    {UINT32_C(0x856530d8),40},
    {UINT32_C(0xf262004e),40},
    {UINT32_C(0x6c0695ed),38},
    {UINT32_C(0x1b01a57b),38},
    {UINT32_C(0x8208f4c1),42},
    {UINT32_C(0xf50fc457),42},
    {UINT32_C(0x65b0d9c6),38},
    {UINT32_C(0x12b7e950),38},
    {UINT32_C(0x8bbeb8ea),42},
    {UINT32_C(0xfcb9887c),42},
    {UINT32_C(0x62dd1ddf),40},
    {UINT32_C(0x15da2d49),40},
    {UINT32_C(0x8cd37cf3),44},
    {UINT32_C(0xfbd44c65),44},
    {UINT32_C(0x4db26158),36},
    {UINT32_C(0x3ab551ce),36},
    {UINT32_C(0xa3bc0074),40},
    {UINT32_C(0xd4bb30e2),40},
    {UINT32_C(0x4adfa541),38},
    {UINT32_C(0x3dd895d7),38},
    {UINT32_C(0xa4d1c46d),42},
    {UINT32_C(0xd3d6f4fb),42},
    {UINT32_C(0x4369e96a),38},
    {UINT32_C(0x346ed9fc),38},
    {UINT32_C(0xad678846),42},
    {UINT32_C(0xda60b8d0),42},
    {UINT32_C(0x44042d73),40},
    {UINT32_C(0x33031de5),40},
    {UINT32_C(0xaa0a4c5f),44},
    {UINT32_C(0xdd0d7cc9),44},
    {UINT32_C(0x5005713c),38},
    {UINT32_C(0x270241aa),38},
    {UINT32_C(0xbe0b1010),42},
    {UINT32_C(0xc90c2086),42},
    {UINT32_C(0x5768b525),40},
    {UINT32_C(0x206f85b3),40},
    {UINT32_C(0xb966d409),44},
    {UINT32_C(0xce61e49f),44},
    {UINT32_C(0x5edef90e),40},
    {UINT32_C(0x29d9c998),40},
    {UINT32_C(0xb0d09822),44},
    {UINT32_C(0xc7d7a8b4),44},
    {UINT32_C(0x59b33d17),42},
    {UINT32_C(0x2eb40d81),42},
    {UINT32_C(0xb7bd5c3b),46},
    {UINT32_C(0xc0ba6cad),46},
    {UINT32_C(0xedb88320),34},
    {UINT32_C(0x9abfb3b6),38},
    {UINT32_C(0x03b6e20c),34},
    {UINT32_C(0x74b1d29a),38},
    {UINT32_C(0xead54739),36},
    {UINT32_C(0x9dd277af),40},
    {UINT32_C(0x04db2615),36},
    {UINT32_C(0x73dc1683),40},
    {UINT32_C(0xe3630b12),36},
    {UINT32_C(0x94643b84),40},
    {UINT32_C(0x0d6d6a3e),36},
    {UINT32_C(0x7a6a5aa8),40},
    {UINT32_C(0xe40ecf0b),38},
    {UINT32_C(0x9309ff9d),42},
    {UINT32_C(0x0a00ae27),38},
    {UINT32_C(0x7d079eb1),42},
    {UINT32_C(0xf00f9344),36},
    {UINT32_C(0x8708a3d2),40},
    {UINT32_C(0x1e01f268),36},
    {UINT32_C(0x6906c2fe),40},
    {UINT32_C(0xf762575d),38},
    {UINT32_C(0x806567cb),42},
    {UINT32_C(0x196c3671),38},
    {UINT32_C(0x6e6b06e7),42},
    {UINT32_C(0xfed41b76),38},
    {UINT32_C(0x89d32be0),42},
    {UINT32_C(0x10da7a5a),38},
    {UINT32_C(0x67dd4acc),42},
    {UINT32_C(0xf9b9df6f),40},
    {UINT32_C(0x8ebeeff9),44},
    {UINT32_C(0x17b7be43),40},
    {UINT32_C(0x60b08ed5),44},
    {UINT32_C(0xd6d6a3e8),36},
    {UINT32_C(0xa1d1937e),40},
    {UINT32_C(0x38d8c2c4),36},
    {UINT32_C(0x4fdff252),40},
    {UINT32_C(0xd1bb67f1),38},
    {UINT32_C(0xa6bc5767),42},
    {UINT32_C(0x3fb506dd),38},
    {UINT32_C(0x48b2364b),42},
    {UINT32_C(0xd80d2bda),38},
    {UINT32_C(0xaf0a1b4c),42},
    {UINT32_C(0x36034af6),38},
    {UINT32_C(0x41047a60),42},
    {UINT32_C(0xdf60efc3),40},
    {UINT32_C(0xa867df55),44},
    {UINT32_C(0x316e8eef),40},
    {UINT32_C(0x4669be79),44},
    {UINT32_C(0xcb61b38c),38},
    {UINT32_C(0xbc66831a),42},
    {UINT32_C(0x256fd2a0),38},
    {UINT32_C(0x5268e236),42},
    {UINT32_C(0xcc0c7795),40},
    {UINT32_C(0xbb0b4703),44},
    {UINT32_C(0x220216b9),40},
    {UINT32_C(0x5505262f),44},
    {UINT32_C(0xc5ba3bbe),40},
    {UINT32_C(0xb2bd0b28),44},
    {UINT32_C(0x2bb45a92),40},
    {UINT32_C(0x5cb36a04),44},
    {UINT32_C(0xc2d7ffa7),42},
    {UINT32_C(0xb5d0cf31),46},
    {UINT32_C(0x2cd99e8b),42},
    {UINT32_C(0x5bdeae1d),46},
    {UINT32_C(0x9b64c2b0),36},
    {UINT32_C(0xec63f226),36},
    {UINT32_C(0x756aa39c),36},
    {UINT32_C(0x026d930a),36},
    {UINT32_C(0x9c0906a9),38},
    {UINT32_C(0xeb0e363f),38},
    {UINT32_C(0x72076785),38},
    {UINT32_C(0x05005713),38},
    {UINT32_C(0x95bf4a82),38},
    {UINT32_C(0xe2b87a14),38},
    {UINT32_C(0x7bb12bae),38},
    {UINT32_C(0x0cb61b38),38},
    {UINT32_C(0x92d28e9b),40},
    {UINT32_C(0xe5d5be0d),40},
    {UINT32_C(0x7cdcefb7),40},
    {UINT32_C(0x0bdbdf21),40},
    {UINT32_C(0x86d3d2d4),38},
    {UINT32_C(0xf1d4e242),38},
    {UINT32_C(0x68ddb3f8),38},
    {UINT32_C(0x1fda836e),38},
    {UINT32_C(0x81be16cd),40},
    {UINT32_C(0xf6b9265b),40},
    {UINT32_C(0x6fb077e1),40},
    {UINT32_C(0x18b74777),40},
    {UINT32_C(0x88085ae6),40},
    {UINT32_C(0xff0f6a70),40},
    {UINT32_C(0x66063bca),40},
    {UINT32_C(0x11010b5c),40},
    {UINT32_C(0x8f659eff),42},
    {UINT32_C(0xf862ae69),42},
    {UINT32_C(0x616bffd3),42},
    {UINT32_C(0x166ccf45),42},
    {UINT32_C(0xa00ae278),38},
    {UINT32_C(0xd70dd2ee),38},
    {UINT32_C(0x4e048354),38},
    {UINT32_C(0x3903b3c2),38},
    {UINT32_C(0xa7672661),40},
    {UINT32_C(0xd06016f7),40},
    {UINT32_C(0x4969474d),40},
    {UINT32_C(0x3e6e77db),40},
    {UINT32_C(0xaed16a4a),40},
    {UINT32_C(0xd9d65adc),40},
    {UINT32_C(0x40df0b66),40},
    {UINT32_C(0x37d83bf0),40},
    {UINT32_C(0xa9bcae53),42},
    {UINT32_C(0xdebb9ec5),42},
    {UINT32_C(0x47b2cf7f),42},
    {UINT32_C(0x30b5ffe9),42},
    {UINT32_C(0xbdbdf21c),40},
    {UINT32_C(0xcabac28a),40},
    {UINT32_C(0x53b39330),40},
    {UINT32_C(0x24b4a3a6),40},
    {UINT32_C(0xbad03605),42},
    {UINT32_C(0xcdd70693),42},
    {UINT32_C(0x54de5729),42},
    {UINT32_C(0x23d967bf),42},
    {UINT32_C(0xb3667a2e),42},
    {UINT32_C(0xc4614ab8),42},
    {UINT32_C(0x5d681b02),42},
    {UINT32_C(0x2a6f2b94),42},
    {UINT32_C(0xb40bbe37),44},
    {UINT32_C(0xc30c8ea1),44},
    {UINT32_C(0x5a05df1b),44},
    {UINT32_C(0x2d02ef8d),44},
};

static inline uint8_t*se_checksum_span64(SeCpu*c,uint64_t address,size_t bytes,size_t*owner){
    size_t count=c->region_count_shared?*c->region_count_shared:c->region_count;
    uint8_t*p=se_native_copy_span64(c,count,address,bytes,0,owner);
    return p&&!se_native_copy_metadata_alias64(c,p,bytes,count)?p:NULL;
}

static inline int se_checksum_crc_loop64(SeCpu*c,uint64_t branch_pc){
    uint64_t index=c->r[10],end=c->r[11];
    /* At the authenticated loop head the positive signed length is R11.
     * Bound each admission so quantum exhaustion falls back to the lift. */
    if(index>=end||end>INT32_MAX)return 0;
    uint64_t bytes=end-index,address=c->r[2]+index;
    if(bytes>65536)bytes=65536;
    bytes=se_checksum_capacity64(c,bytes,48);
    if(bytes<4)return 0;
    if(c->r[2]>UINT64_MAX-index||address>UINT64_MAX-bytes||!se_checksum_budget64(c,bytes*48))return 0;
    int saved_errno=errno;
    if(c->region_gate&&pthread_rwlock_rdlock(c->region_gate)){errno=saved_errno;return 0;}
    size_t owner=0;uint8_t*p=se_checksum_span64(c,address,(size_t)bytes,&owner);
    if(!p){if(c->region_gate)pthread_rwlock_unlock(c->region_gate);errno=saved_errno;return 0;}
    uint32_t crc=(uint32_t)c->r[9],last=0;uint64_t steps=0;
    for(size_t i=0;i<(size_t)bytes;++i){
        SeChecksumCrcByte64 t=se_checksum_crc_bytes64[(uint8_t)(se_checksum_byte64(p+i)^crc)];
        last=t.value;crc=(crc>>8)^last;steps+=t.steps;
    }
    c->r[0]=last;c->r[9]=crc;c->r[10]=index+bytes;
    (void)se_sub(c,index+bytes,end,64);c->steps+=steps;c->rip=branch_pc;se_region_hint=owner;
    if(c->region_gate)pthread_rwlock_unlock(c->region_gate);
    se_checksum_event64(0,(size_t)bytes,branch_pc);
    errno=saved_errno;return 1;
}

static inline int se_checksum_adler_loop64(SeCpu*c,uint64_t branch_pc,int tail){
    uint64_t rounds=c->r[2],address=c->r[10];
    /* Both authenticated loops process sixteen bytes per iteration. A full
     * block has a DWORD decrement; the tail uses a QWORD decrement and also
     * decrements R8D. Reject non-canonical full-block counter high bits. */
    if(!rounds||rounds>4096||(!tail&&rounds>UINT32_MAX))return 0;
    size_t bytes=(size_t)rounds*16;
    if(address>UINT64_MAX-bytes||!se_checksum_budget64(c,rounds*(tail?52:51)))return 0;
    int saved_errno=errno;
    if(c->region_gate&&pthread_rwlock_rdlock(c->region_gate)){errno=saved_errno;return 0;}
    size_t owner=0;uint8_t*p=se_checksum_span64(c,address,bytes,&owner);
    if(!p){if(c->region_gate)pthread_rwlock_unlock(c->region_gate);errno=saved_errno;return 0;}
    uint32_t a=(uint32_t)c->r[1],b=(uint32_t)c->r[9],last=0;
    for(size_t i=0;i<bytes;++i){last=se_checksum_byte64(p+i);a+=last;b+=a;}
    c->r[0]=last;c->r[1]=a;c->r[9]=b;c->r[10]=address+bytes;c->r[2]=0;
    if(tail){c->r[8]=(uint32_t)((uint32_t)c->r[8]-(uint32_t)bytes);(void)se_sub(c,1,1,64);}
    else (void)se_add(c,1,UINT32_MAX,32);
    c->steps+=rounds*(tail?52:51);c->rip=branch_pc;se_region_hint=owner;
    if(c->region_gate)pthread_rwlock_unlock(c->region_gate);
    se_checksum_event64(tail?2:1,bytes,branch_pc);
    errno=saved_errno;return 1;
}
#endif
