/* Exact REP MOVSW/MOVSD/MOVSQ (66 F3 A5 / F3 A5 / F3 48 A5), 64-bit address and count.
 * Element by element in architectural order: load [RSI], store [RDI], then RSI/RDI step by
 * +-size per DF and RCX decrements; each completed element commits before the next memory
 * or step-budget stop (same policy as se_rep_stos*). Overlap behaves like the sequential
 * element order. Flags, DF and MXCSR are unchanged. Lift extension header (lift_ext_repmovs). */
#ifndef SE64_REP_MOVS64_H
#define SE64_REP_MOVS64_H
static inline int se_rep_movs64(SeCpu*c,unsigned size){
 if(c->error)return c->error;
 if(size!=2&&size!=4&&size!=8)return c->error=SE_TARGET;
 const uint64_t step=(c->flags&UINT64_C(0x400))?(uint64_t)0-size:size;
 while(c->r[1]){
  uint64_t v=se_load(c,c->r[6],size);if(c->error)return c->error;
  se_store(c,c->r[7],v,size);if(c->error)return c->error;
  --c->r[1];c->r[6]+=step;c->r[7]+=step;
  if(++c->steps>c->step_limit)return c->error=SE_STEPS;
 }
 return SE_OK;
}
#endif
