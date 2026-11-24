/* ABI between the native XAudio voice graph and a privately built static
 * translation of the user's pinned original XAudio2_7.dll reverb class.
 * Each instance owns an isolated SeCpu and original DLL/heap memory. The
 * native mixer never enters or reads the main game's guest CPU/memory. */
#ifndef SE64_ORIGINAL_REVERB64_H
#define SE64_ORIGINAL_REVERB64_H
#include <stddef.h>
#include <stdint.h>
#define SE_ORIGINAL_REVERB_ABI64 1u
typedef struct SeOriginalReverb64 SeOriginalReverb64;
typedef struct {
 uint32_t abi,size;
 int (*create)(SeOriginalReverb64**,uint32_t*);
 int (*destroy)(SeOriginalReverb64*);
 int (*registration)(SeOriginalReverb64*,uint8_t[1068],uint32_t*);
 int (*initialize)(SeOriginalReverb64*,uint32_t*);
 int (*parameters)(SeOriginalReverb64*,void*,uint32_t,int);
 int (*lock)(SeOriginalReverb64*,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t*);
 int (*unlock)(SeOriginalReverb64*);
 int (*reset)(SeOriginalReverb64*);
 int (*process)(SeOriginalReverb64*,const float*,float*,uint32_t,uint32_t,uint32_t,uint32_t*,uint32_t*);
 int (*frames)(SeOriginalReverb64*,uint32_t,uint32_t,uint32_t*);
} SeOriginalReverbOps64;
/* DSO entry point: generated proprietary code/image must remain private. */
const SeOriginalReverbOps64*se_original_reverb_ops64(void);
#endif
