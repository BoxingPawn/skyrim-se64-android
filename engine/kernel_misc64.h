/* Typed Win64 KERNEL32 misc imports. Independent implementation, bounded
 * profile only: MulDiv exact-division integer math, IsDebuggerPresent FALSE,
 * IsProcessorFeaturePresent with an explicit SSE4.2/AVX2-capable host table
 * (identifiers outside the verified subset return FALSE), GetCurrentProcess
 * pseudo handle, GetCommandLineA/GetComputerNameA from declared state,
 * GetDriveTypeA/GetLogicalDriveStringsA for the single declared root "Z:\"
 * and GetDiskFreeSpaceExA as statvfs on the declared native root.
 * Never invents success outside this profile: unsupported inputs stop with
 * SE_TARGET before any guest write, leaving registers/flags/MXCSR/LastError
 * unchanged. No host pointers are exposed to the guest. */
#ifndef SE64_KERNEL_MISC64_H
#define SE64_KERNEL_MISC64_H
#include "crt.h"
#include "win64.h"
#include <sys/statvfs.h>
enum{SE_KERNEL_MISC_NAME_MAX=64};
typedef struct{uint64_t command_line;const char*computer_name;const char*drive_root;const char*native_root;}SeKernelMisc64;
/* PF_* identifiers as numbered by winnt.h. The table mirrors the conservative
 * AMD64/SSE2 production CPU profile the backend declares (CPUID.1 EDX
 * 0x078bfbff: CX8, MMX, FXSR, SSE, SSE2, RDTSC; crt_prefix_driver.c states no
 * AVX feature is advertised by a production backend). Every other identifier -
 * the PPC/Alpha/3DNow!/ARM-only ones, PAE/NX/XSAVE and the SSSE3..AVX512F ids
 * 36..41 - is FALSE: the guest CPU only implements the SSE2 baseline, so a
 * TRUE there would be invented success. Unknown ids also return FALSE, which
 * is what a processor lacking the feature reports. */
typedef struct{unsigned feature;int present;}SeProcessorFeature64;
static const SeProcessorFeature64 se_processor_features64[]={
 {0,0},  /* PF_FLOATING_POINT_PRECISION_ERRATA */
 {1,0},  /* PF_FLOATING_POINT_EMULATED */
 {2,1},  /* PF_COMPARE_EXCHANGE_DOUBLE (CX8) */
 {3,1},  /* PF_MMX_INSTRUCTIONS_AVAILABLE */
 {4,0},  /* PF_PPC_MOVEMEM_64BIT_OK */
 {5,0},  /* PF_ALPHA_BYTE_INSTRUCTIONS */
 {6,1},  /* PF_XMMI_INSTRUCTIONS_AVAILABLE (SSE) */
 {7,0},  /* PF_3DNOW_INSTRUCTIONS_AVAILABLE */
 {8,1},  /* PF_RDTSC_INSTRUCTION_AVAILABLE */
 {9,0},  /* PF_PAE_ENABLED */
 {10,1}, /* PF_XMMI64_INSTRUCTIONS_AVAILABLE (SSE2) */
 {11,0}, /* PF_SSE_DWORD_MODE */
 {12,0}, /* PF_NX_ENABLED */
 {13,0}, /* PF_SSE3_INSTRUCTIONS_AVAILABLE */
 {14,0}, /* PF_COMPARE_EXCHANGE128 (cmpxchg16b) */
 {15,0}, /* PF_COMPARE64_EXCHANGE128 (Itanium) */
 {16,0}, /* PF_CHANNELS_ENABLED */
 {17,0}, /* PF_XSAVE_ENABLED */
 {36,0}, /* PF_SSSE3_INSTRUCTIONS_AVAILABLE */
 {37,0}, /* PF_SSE4_1_INSTRUCTIONS_AVAILABLE */
 {38,0}, /* PF_SSE4_2_INSTRUCTIONS_AVAILABLE */
 {39,0}, /* PF_AVX_INSTRUCTIONS_AVAILABLE */
 {40,0}, /* PF_AVX2_INSTRUCTIONS_AVAILABLE */
 {41,0}};/* PF_AVX512F_INSTRUCTIONS_AVAILABLE */
static inline int se_is_processor_feature_present_import(SeCpu*c){
 uint32_t feature=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 int present=0;
 for(size_t i=0;i<sizeof(se_processor_features64)/sizeof(se_processor_features64[0]);++i)
  if(se_processor_features64[i].feature==feature){present=se_processor_features64[i].present;break;}
 return se_crt_return(c,(uint64_t)(uint32_t)present);
}
static inline int se_is_debugger_present_import(SeCpu*c){return se_crt_return(c,0);}
static inline int se_get_current_process_import(SeCpu*c){return se_crt_return(c,UINT64_MAX);}
static inline int se_get_command_line_a_import(SeCpu*c,const SeKernelMisc64*state){
 if(!state||!state->command_line)return c->error=SE_TARGET;
 if(!se_ptr(c,state->command_line,1,0))return c->error;
 return se_crt_return(c,state->command_line);
}
static inline int se_muldiv_import(SeCpu*c){
 if(c->error)return c->error;
 int32_t number=(int32_t)se_winarg(c,0),numerator=(int32_t)se_winarg(c,1),denominator=(int32_t)se_winarg(c,2);if(c->error)return c->error;
 __int128 product=(__int128)number*numerator;
 if(!denominator)return se_crt_return(c,UINT64_MAX); /* documented: zero denominator yields -1 */
 if(product%(__int128)denominator)return c->error=SE_TARGET; /* MulDiv's rounding rule is not verified from original data */
 __int128 quotient=product/(__int128)denominator;
 if(quotient<INT32_MIN||quotient>INT32_MAX)return se_crt_return(c,UINT64_MAX); /* overflow yields -1 */
 return se_crt_return(c,(uint64_t)(uint32_t)(int32_t)quotient);
}
/* Guest root name equal (ASCII case-insensitive) to the declared drive root.
 * Accepts "Z:" followed by any bounded run of '/' or '\' separators, and the
 * NULL "root of the current directory" spelling. Anything else is another
 * drive (or not a root at all) and never matches. */
static inline int se_kernel_root_match(SeCpu*c,const SeKernelMisc64*state,uint64_t name){
 if(!state->drive_root)return c->error=SE_TARGET,0;
 size_t n=strnlen(state->drive_root,8);if(n<2||state->drive_root[1]!=':')return c->error=SE_TARGET,0;
 if(!name)return 1; /* NULL: root of the current directory, still the declared drive */
 for(size_t i=0;;++i){
  if(i>=n+SE_KERNEL_MISC_NAME_MAX)return 0; /* bounded: not a root spelling */
  uint64_t a=name+i;if(a<name)return c->error=SE_MEMORY,0;
  unsigned ch=(unsigned)se_load(c,a,1);if(c->error)return 0;
  if(!ch)return i>=2;                 /* "Z:", "Z:\", "Z:/" ... all the root */
  if(i<2){unsigned expected=(unsigned char)state->drive_root[i];
   if(ch>='a'&&ch<='z')ch-=32;if(expected>='a'&&expected<='z')expected-=32;
   if(ch!=expected)return 0;continue;}
  if(ch!='/'&&ch!='\\')return 0;      /* only separators may follow the drive */
 }
}
static inline int se_get_drive_type_a_import(SeCpu*c,const SeKernelMisc64*state){
 if(c->error)return c->error;
 if(!state->drive_root)return c->error=SE_TARGET;
 uint64_t name=se_winarg(c,0);if(c->error)return c->error;
 int matched=se_kernel_root_match(c,state,name);if(c->error)return c->error;
 return se_crt_return(c,matched?3:1); /* DRIVE_FIXED : DRIVE_NO_ROOT_DIR */
}
static inline int se_get_logical_drive_strings_a_import(SeCpu*c,const SeKernelMisc64*state){
 if(c->error)return c->error;
 if(!state->drive_root)return c->error=SE_TARGET;
 uint32_t length=(uint32_t)se_winarg(c,0);uint64_t buffer=se_winarg(c,1);if(c->error)return c->error;
 char text[8];int n=snprintf(text,sizeof(text),"%s\\",state->drive_root);if(n<0||n>3)return c->error=SE_TARGET;
 uint32_t required=(uint32_t)n+2; /* "Z:\" NUL plus the list terminator NUL */
 if(length<required||!buffer)return se_crt_return(c,required);
 if(!se_ptr(c,buffer,required,1))return c->error;
 for(uint32_t i=0;i<(uint32_t)n+1;++i)se_store(c,buffer+i,(unsigned char)text[i],1);
 se_store(c,buffer+n+1,0,1);if(c->error)return c->error;
 return se_crt_return(c,required);
}
static inline int se_get_computer_name_a_import(SeCpu*c,const SeKernelMisc64*state){
 if(c->error)return c->error;
 if(!state||!state->computer_name)return c->error=SE_TARGET;
 uint64_t buffer=se_winarg(c,0),sizep=se_winarg(c,1);if(c->error)return c->error;
 if(!buffer||!sizep)return c->error=SE_TARGET;
 uint32_t size=(uint32_t)se_load(c,sizep,4);if(c->error)return c->error;
 size_t n=strnlen(state->computer_name,SE_KERNEL_MISC_NAME_MAX);
 if(n==SE_KERNEL_MISC_NAME_MAX)return c->error=SE_TARGET;
 if(!se_ptr(c,sizep,4,1))return c->error;
 if(size<n+1){se_store(c,sizep,(uint32_t)(n+1),4);if(c->error)return c->error;se_win_error(c,122);return c->error?c->error:se_crt_return(c,0);}
 if(!se_ptr(c,buffer,n+1,1))return c->error;
 for(size_t i=0;i<n;++i)se_store(c,buffer+i,(unsigned char)state->computer_name[i],1);
 se_store(c,buffer+n,0,1);se_store(c,sizep,(uint32_t)n,4);if(c->error)return c->error;
 se_win_error(c,0);return c->error?c->error:se_crt_return(c,1);
}
static inline int se_get_disk_free_space_ex_a_import(SeCpu*c,const SeKernelMisc64*state){
 if(c->error)return c->error;
 if(!state||!state->native_root)return c->error=SE_TARGET;
 uint64_t name=se_winarg(c,0),out[3]={se_winarg(c,1),se_winarg(c,2),se_winarg(c,3)};if(c->error)return c->error;
 int matched=se_kernel_root_match(c,state,name);if(c->error||!matched)return c->error?c->error:(c->error=SE_TARGET);
 struct statvfs status;
 if(statvfs(state->native_root,&status)||!status.f_frsize)return c->error=SE_TARGET;
 uint64_t values[3];
 values[0]=(uint64_t)status.f_bavail*status.f_frsize;values[1]=(uint64_t)status.f_blocks*status.f_frsize;values[2]=(uint64_t)status.f_bfree*status.f_frsize;
 for(unsigned i=0;i<3;++i)if(out[i]&&!se_ptr(c,out[i],8,1))return c->error;
 for(unsigned i=0;i<3;++i)if(out[i])se_store(c,out[i],values[i],8);
 if(c->error)return c->error;
 se_win_error(c,0);return c->error?c->error:se_crt_return(c,1);
}
#endif
