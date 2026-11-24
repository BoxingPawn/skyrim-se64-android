/* LOCK OR memory: sequentially consistent RMW, with x86 logical flags.
 * Like the existing atomic helpers, unsupported alignment stops before access.
 * All concurrent accesses to this word must use the same atomic discipline. */
#ifndef SE64_LOCK_OR64_H
#define SE64_LOCK_OR64_H
#include "runtime.h"
static inline int se_lock_or64(SeCpu*c,uint64_t address,uint64_t value,unsigned bytes){
 if(c->error)return c->error;
 if(bytes!=1&&bytes!=2&&bytes!=4&&bytes!=8)return c->error=SE_TARGET;
 uint8_t*p=se_ptr(c,address,bytes,1);if(!p)return c->error;
 if((address&(bytes-1))||((uintptr_t)p&(bytes-1)))return c->error=SE_ALIGNMENT;
 uint64_t old;
#define SE_OR_CASE(N,T) case N:old=__atomic_fetch_or((T*)(void*)p,(T)value,__ATOMIC_SEQ_CST);break
 switch(bytes){SE_OR_CASE(1,uint8_t);SE_OR_CASE(2,uint16_t);SE_OR_CASE(4,uint32_t);SE_OR_CASE(8,uint64_t);default:return c->error=SE_TARGET;}
#undef SE_OR_CASE
 se_logic(c,old|value,bytes*8);return c->error;
}
#endif
