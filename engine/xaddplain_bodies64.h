/* Generated synthetic XADD bodies. No game bytes. */
#include "runtime.h"
static int se_xaddplain_0(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{uint8_t*p=se_ptr(c,(UINT64_C(0x0)+(se_reg(c,0,64,0)*1)),1,1);if(!p)return c->error;a=0;for(unsigned j=0;j<1;++j)a|=(uint64_t)p[j]<<(j*8);b=se_reg(c,1,8,0);t=se_add(c,a,b,8);for(unsigned j=0;j<1;++j)p[j]=(uint8_t)(t>>(j*8));se_put(c,1,8,0,a);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_1(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{uint8_t*p=se_ptr(c,(UINT64_C(0x0)+(se_reg(c,0,64,0)*1)),2,1);if(!p)return c->error;a=0;for(unsigned j=0;j<2;++j)a|=(uint64_t)p[j]<<(j*8);b=se_reg(c,1,16,0);t=se_add(c,a,b,16);for(unsigned j=0;j<2;++j)p[j]=(uint8_t)(t>>(j*8));se_put(c,1,16,0,a);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_2(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{uint8_t*p=se_ptr(c,(UINT64_C(0x0)+(se_reg(c,0,64,0)*1)),4,1);if(!p)return c->error;a=0;for(unsigned j=0;j<4;++j)a|=(uint64_t)p[j]<<(j*8);b=se_reg(c,1,32,0);t=se_add(c,a,b,32);for(unsigned j=0;j<4;++j)p[j]=(uint8_t)(t>>(j*8));se_put(c,1,32,0,a);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_3(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{uint8_t*p=se_ptr(c,(UINT64_C(0x0)+(se_reg(c,0,64,0)*1)),8,1);if(!p)return c->error;a=0;for(unsigned j=0;j<8;++j)a|=(uint64_t)p[j]<<(j*8);b=se_reg(c,1,64,0);t=se_add(c,a,b,64);for(unsigned j=0;j<8;++j)p[j]=(uint8_t)(t>>(j*8));se_put(c,1,64,0,a);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_4(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,8,0);b=se_reg(c,1,8,0);t=se_add(c,a,b,8);se_put(c,1,8,0,a);se_put(c,0,8,0,t);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_5(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,16,0);b=se_reg(c,1,16,0);t=se_add(c,a,b,16);se_put(c,1,16,0,a);se_put(c,0,16,0,t);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_6(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,32,0);b=se_reg(c,1,32,0);t=se_add(c,a,b,32);se_put(c,1,32,0,a);se_put(c,0,32,0,t);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_7(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,64,0);b=se_reg(c,1,64,0);t=se_add(c,a,b,64);se_put(c,1,64,0,a);se_put(c,0,64,0,t);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_8(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{uint8_t*p=se_ptr(c,(UINT64_C(0x0)+(se_reg(c,0,64,0)*1)),1,1);if(!p)return c->error;a=0;for(unsigned j=0;j<1;++j)a|=(uint64_t)p[j]<<(j*8);b=se_reg(c,0,8,0);t=se_add(c,a,b,8);for(unsigned j=0;j<1;++j)p[j]=(uint8_t)(t>>(j*8));se_put(c,0,8,0,a);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_9(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{uint8_t*p=se_ptr(c,(UINT64_C(0x0)+(se_reg(c,0,64,0)*1)),1,1);if(!p)return c->error;a=0;for(unsigned j=0;j<1;++j)a|=(uint64_t)p[j]<<(j*8);b=se_reg(c,0,8,8);t=se_add(c,a,b,8);for(unsigned j=0;j<1;++j)p[j]=(uint8_t)(t>>(j*8));se_put(c,0,8,8,a);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_10(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,8,0);b=se_reg(c,0,8,0);t=se_add(c,a,b,8);se_put(c,0,8,0,a);se_put(c,0,8,0,t);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_11(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,16,0);b=se_reg(c,0,16,0);t=se_add(c,a,b,16);se_put(c,0,16,0,a);se_put(c,0,16,0,t);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_12(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,32,0);b=se_reg(c,0,32,0);t=se_add(c,a,b,32);se_put(c,0,32,0,a);se_put(c,0,32,0,t);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_13(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,64,0);b=se_reg(c,0,64,0);t=se_add(c,a,b,64);se_put(c,0,64,0,a);se_put(c,0,64,0,t);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_14(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,8,0);b=se_reg(c,0,8,8);t=se_add(c,a,b,8);se_put(c,0,8,8,a);se_put(c,0,8,0,t);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_15(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,0,8,8);b=se_reg(c,0,8,0);t=se_add(c,a,b,8);se_put(c,0,8,0,a);se_put(c,0,8,8,t);}
goto L_1003;
L_1003:
c->rip=UINT64_C(0x1003);
se_instruction_observe64(c,UINT64_C(0x1003));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_16(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,8,8,0);b=se_reg(c,9,8,0);t=se_add(c,a,b,8);se_put(c,9,8,0,a);se_put(c,8,8,0,t);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_17(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,8,16,0);b=se_reg(c,9,16,0);t=se_add(c,a,b,16);se_put(c,9,16,0,a);se_put(c,8,16,0,t);}
goto L_1005;
L_1005:
c->rip=UINT64_C(0x1005);
se_instruction_observe64(c,UINT64_C(0x1005));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_18(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,8,32,0);b=se_reg(c,9,32,0);t=se_add(c,a,b,32);se_put(c,9,32,0,a);se_put(c,8,32,0,t);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static int se_xaddplain_19(SeCpu *c) {
uint64_t a,b,t; uint8_t va[16],vb[16];
goto L_1000;
L_1000:
c->rip=UINT64_C(0x1000);
se_instruction_observe64(c,UINT64_C(0x1000));
if(se_step(c))return c->error;
{a=se_reg(c,8,64,0);b=se_reg(c,9,64,0);t=se_add(c,a,b,64);se_put(c,9,64,0,a);se_put(c,8,64,0,t);}
goto L_1004;
L_1004:
c->rip=UINT64_C(0x1004);
se_instruction_observe64(c,UINT64_C(0x1004));
if(se_step(c))return c->error;
return c->error=SE_TRAP;
}
static const struct XaddForm {int(*body)(SeCpu*);unsigned bits;int dst;unsigned dshift,src,sshift,length;} xadd_forms[]={{se_xaddplain_0,8,-1,0,1,0,3},{se_xaddplain_1,16,-1,0,1,0,4},{se_xaddplain_2,32,-1,0,1,0,3},{se_xaddplain_3,64,-1,0,1,0,4},{se_xaddplain_4,8,0,0,1,0,3},{se_xaddplain_5,16,0,0,1,0,4},{se_xaddplain_6,32,0,0,1,0,3},{se_xaddplain_7,64,0,0,1,0,4},{se_xaddplain_8,8,-1,0,0,0,3},{se_xaddplain_9,8,-1,0,0,8,3},{se_xaddplain_10,8,0,0,0,0,3},{se_xaddplain_11,16,0,0,0,0,4},{se_xaddplain_12,32,0,0,0,0,3},{se_xaddplain_13,64,0,0,0,0,4},{se_xaddplain_14,8,0,0,0,8,3},{se_xaddplain_15,8,0,8,0,0,3},{se_xaddplain_16,8,8,0,9,0,4},{se_xaddplain_17,16,8,0,9,0,5},{se_xaddplain_18,32,8,0,9,0,4},{se_xaddplain_19,64,8,0,9,0,4}};
