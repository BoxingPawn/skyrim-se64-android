/*
 * Bounded AMD64 Windows table-unwind primitives for lifted guest code.
 * This operates only on guest addresses and the mapped PE image in SeCpu.
 * It deliberately reports unsupported unwind encodings instead of guessing.
 */
#ifndef SE64_SEH64_H
#define SE64_SEH64_H
#include "runtime.h"

typedef struct { uint32_t begin, end, unwind; } SeRuntimeFunction64;
typedef struct {
    uint64_t image_base;
    uint32_t exception_rva, exception_size;
} SeUnwindImage64;
/* Loaded static PE images only; size bounds distinguish a genuine leaf in a
 * module from an address outside every loaded image. No dynamic tables. */
typedef struct {
    SeUnwindImage64 image;
    uint64_t size;
} SeUnwindModule64;
typedef struct {
    uint64_t rip, rsp, r[16];
    uint8_t xmm[16][16];
    uint32_t mxcsr;
    uint32_t eflags; /* CONTEXT.EFlags, used by collided-context restoration */
} SeContext64;
typedef struct {
    uint64_t image_base, function_entry, establisher_frame;
    uint64_t handler_data, language_handler;
    uint8_t is_function_entry;
} SeUnwindResult64;

enum { SE_UNWIND_OK=0, SE_UNWIND_NOT_FOUND=1, SE_UNWIND_UNSUPPORTED=2,
       SE_UNWIND_BAD_IMAGE=3 };

static inline uint32_t se_u32(SeCpu *c,uint64_t a){return (uint32_t)se_load(c,a,4);}
static inline uint64_t se_u64(SeCpu *c,uint64_t a){return se_load(c,a,8);}
static inline int se_unwind_read_entry64(SeCpu*c,const SeUnwindImage64*i,uint32_t n,SeRuntimeFunction64*out){
    uint64_t off=(uint64_t)i->exception_rva+(uint64_t)n*12;
    if(off>UINT64_MAX-i->image_base||i->image_base+off>UINT64_MAX-11||
       (uint64_t)n*12+12>i->exception_size)return SE_UNWIND_BAD_IMAGE;
    uint64_t a=i->image_base+off;
    out->begin=se_u32(c,a);out->end=se_u32(c,a+4);out->unwind=se_u32(c,a+8);
    if(c->error||out->begin>=out->end||!out->unwind)return SE_UNWIND_BAD_IMAGE;
    return SE_UNWIND_OK;
}
/* Binary search IMAGE_DIRECTORY_ENTRY_EXCEPTION; the PE table is sorted by BeginAddress. */
static inline int se_rtl_lookup_function_entry_at64(SeCpu*c,const SeUnwindImage64*i,uint64_t pc,SeRuntimeFunction64*out,uint64_t*base,uint64_t*entry){
    if(!i||!out||!base||pc<i->image_base)return SE_UNWIND_NOT_FOUND;
    uint64_t rel=pc-i->image_base;if(rel>UINT32_MAX)return SE_UNWIND_NOT_FOUND;
    uint32_t n=i->exception_size/12,lo=0,hi=n;
    if(i->exception_size%12||(i->exception_size&&!i->exception_rva))return SE_UNWIND_BAD_IMAGE;
    while(lo<hi){uint32_t m=lo+(hi-lo)/2;SeRuntimeFunction64 e;int rc=se_unwind_read_entry64(c,i,m,&e);if(rc)return rc;
        if(rel<e.begin)hi=m;else if(rel>=e.end)lo=m+1;else{*out=e;*base=i->image_base;
            if(entry)*entry=i->image_base+(uint64_t)i->exception_rva+(uint64_t)m*12;
            return SE_UNWIND_OK;}}
    return c->error?SE_UNWIND_BAD_IMAGE:SE_UNWIND_NOT_FOUND;
}
static inline int se_rtl_lookup_function_entry64(SeCpu*c,const SeUnwindImage64*i,uint64_t pc,SeRuntimeFunction64*out,uint64_t*base){
    return se_rtl_lookup_function_entry_at64(c,i,pc,out,base,NULL);
}
/* Saved guest addresses, never host pointers. winnt.h orders FloatingContext
 * before IntegerContext in KNONVOLATILE_CONTEXT_POINTERS. */
typedef struct { uint64_t floating[16], integer[16]; } SeUnwindPointers64;
static inline int se_unwind_nv64(unsigned r){return r==3||r==5||r==6||r==7||r>=12;}
static inline int se_unwind_add64(uint64_t a,uint64_t b,uint64_t*out){
    if(b>UINT64_MAX-a)return SE_UNWIND_BAD_IMAGE;*out=a+b;return 0;
}
/* Probe instruction bytes without turning a non-epilogue lookahead beyond a
 * mapped code page into an architectural memory fault. */
static inline int se_unwind_codebyte64(SeCpu*c,uint64_t pc,uint8_t*out){
    int error=c->error;uint8_t*p=se_ptr(c,pc,1,0);c->error=error;
    if(!p)return 0;*out=*p;return 1;
}
static inline int se_unwind_insn64(SeCpu*c,uint64_t pc,uint8_t*b,unsigned n){
    if(pc>UINT64_MAX-(n-1))return 0;
    for(unsigned k=0;k<n;k++)if(!se_unwind_codebyte64(c,pc+k,b+k))return 0;return 1;
}
/* Recognize first, then simulate: a body instruction resembling ADD/POP must
 * never partially change the context. Valid x64 v1 epilogues are one stack
 * adjustment, zero or more nonvolatile POPs, then RET or a legal tail JMP. */
static inline int se_unwind_epilogue64(SeCpu*c,const SeUnwindImage64*i,
        SeRuntimeFunction64 f,uint64_t pc,unsigned fr,SeContext64*x,
        SeUnwindPointers64*loc){
    uint8_t b[8];uint64_t pos=pc,adjust=0;unsigned ar=0;int mode=0;
    if(!se_unwind_insn64(c,pos,b,1))return 0;
    if(se_unwind_insn64(c,pos,b,4)&&b[0]==0x48&&b[1]==0x83&&b[2]==0xc4){
        if(b[3]&0x80)return 0;mode=1;adjust=b[3];pos+=4;
    }else if(se_unwind_insn64(c,pos,b,7)&&b[0]==0x48&&b[1]==0x81&&b[2]==0xc4){
        uint32_t d;memcpy(&d,b+3,4);if(d&0x80000000u)return 0;mode=1;adjust=d;pos+=7;
    }else if(se_unwind_insn64(c,pos,b,4)&&(b[0]==0x48||b[0]==0x49)&&b[1]==0x8d&&
             (b[2]&0x38)==0x20&&((b[2]>>6)==1||(b[2]>>6)==2)&&(b[2]&7)!=4){
        ar=(b[2]&7)+((b[0]&1)?8:0);if(!fr||ar!=(fr&15))return 0;
        if((b[2]>>6)==1){adjust=(uint64_t)(int64_t)(int8_t)b[3];pos+=4;}
        else{int32_t d;if(!se_unwind_insn64(c,pos,b,7))return 0;memcpy(&d,b+3,4);adjust=(uint64_t)(int64_t)d;pos+=7;}mode=2;
    }
    unsigned pops[32],np=0;
    for(;;){
        if(!se_unwind_insn64(c,pos,b,1))return 0;
        unsigned r,len=1;
        if(b[0]>=0x58&&b[0]<=0x5f)r=b[0]-0x58;
        else if((b[0]&0xf0)==0x40&&se_unwind_insn64(c,pos,b,2)&&b[1]>=0x58&&b[1]<=0x5f){r=b[1]-0x58+((b[0]&1)?8:0);len=2;}
        else break;
        if(!se_unwind_nv64(r)||np==32)return 0;pops[np++]=r;pos+=len;
    }
    unsigned retadd=0;int terminal=0;
    if(b[0]==0xc3)terminal=1;
    else if(b[0]==0xc2&&se_unwind_insn64(c,pos,b,3)){retadd=b[1]|((unsigned)b[2]<<8);terminal=1;}
    else if(b[0]==0xf3&&se_unwind_insn64(c,pos,b,2)&&b[1]==0xc3)terminal=1;
    else if((b[0]==0xeb||b[0]==0xe9)&&se_unwind_insn64(c,pos,b,b[0]==0xeb?2:5)){
        int64_t d;if(b[0]==0xeb)d=(int8_t)b[1];else{int32_t q;memcpy(&q,b+1,4);d=q;}
        uint64_t dest=pos+(b[0]==0xeb?2:5)+(uint64_t)d;
        terminal=dest<i->image_base+f.begin||dest>=i->image_base+f.end;
    }else if(b[0]==0xff&&se_unwind_insn64(c,pos,b,2)&&(b[1]&0xf8)==0x20){
        /* mod=00 /4 is the ABI tail-memory form (RIP-relative and SIB too). */
        unsigned len=(b[1]&7)==5?6:((b[1]&7)==4?3:2);
        if(len==3){if(!se_unwind_insn64(c,pos,b,3))return 0;if((b[2]&7)==5)len=7;}
        terminal=se_unwind_insn64(c,pos,b,len);
    }else if((b[0]&0xf8)==0x48&&se_unwind_insn64(c,pos,b,3)&&b[1]==0xff&&(b[2]&0xf8)==0xe0)terminal=1;
    if(!terminal)return 0;
    SeContext64 y=*x;SeUnwindPointers64 lp;if(loc)lp=*loc;
    if(mode==1){if(se_unwind_add64(y.rsp,adjust,&y.rsp))return -1;}
    if(mode==2){ /* signed displacement with modulo address arithmetic */
        uint64_t v=y.r[ar]+adjust;
        if((int64_t)adjust>=0?v<y.r[ar]:v>y.r[ar])return -1;y.rsp=v;
    }
    for(unsigned k=0;k<np;k++){
        uint64_t a=y.rsp;if(a>UINT64_MAX-8)return -1;
        y.r[pops[k]]=se_u64(c,a);if(c->error)return -1;if(loc)lp.integer[pops[k]]=a;y.rsp+=8;
    }
    if(y.rsp>UINT64_MAX-8-retadd)return -1;y.rip=se_u64(c,y.rsp);if(c->error)return -1;
    y.rsp+=8+retadd;y.r[4]=y.rsp;*x=y;if(loc)*loc=lp;return 1;
}
/* Full documented version-1 UWOP set. Reserved opcodes (6/7 and >=11),
 * version-2 metadata and malformed records stop explicitly. No count cap
 * below the actual 8-bit CountOfCodes field. */
static inline int se_unwind_codes_ex64(SeCpu*c,const SeUnwindImage64*i,
        SeRuntimeFunction64 f,uint64_t control,SeContext64*x,uint64_t*est,
        uint64_t*handler_data,uint64_t*handler,SeUnwindPointers64*loc){
    SeContext64 y=*x;SeUnwindPointers64 lp;if(loc)lp=*loc;
    uint64_t result_est=y.rsp,result_hd=0,result_h=0;
    int machine=0,handler_allowed=0;unsigned depth=0;uint64_t framebase=0;
    uint64_t off=control-(i->image_base+(uint64_t)f.begin);
    if(f.begin>=f.end||i->image_base>UINT64_MAX-f.end||off>=(uint64_t)f.end-f.begin)return SE_UNWIND_BAD_IMAGE;
    for(;;){
        if(!f.unwind||i->image_base>UINT64_MAX-f.unwind)return SE_UNWIND_BAD_IMAGE;
        uint64_t u=i->image_base+f.unwind;
        if(u>UINT64_MAX-4)return SE_UNWIND_BAD_IMAGE;
        uint8_t*p=se_ptr(c,u,4,0);if(!p)return SE_UNWIND_BAD_IMAGE;
        unsigned version=p[0]&7,fl=p[0]>>3,prolog=p[1],count=p[2],fr=p[3];
        if(version!=1)return SE_UNWIND_UNSUPPORTED;
        if(fl&~7u||(fl&4&&fl&3)||(!(fr&15)&&(fr>>4)))return SE_UNWIND_BAD_IMAGE;
        if(fr&&!se_unwind_nv64(fr&15))return SE_UNWIND_BAD_IMAGE;
        uint64_t bytes=4+(uint64_t)((count+1)&~1u)*2;
        if(bytes>UINT64_MAX-u||!se_ptr(c,u,(size_t)bytes,0))return SE_UNWIND_BAD_IMAGE;
        unsigned offset=depth?UINT32_MAX:(unsigned)off;
        int inpro=offset<prolog,fp_set=!inpro;
        /* Validate EVERY record, including not-yet-executed prologue codes. */
        unsigned prev=256;
        for(unsigned j=0;j<count;){
            unsigned op=(unsigned)se_load(c,u+4+2*j,2),kind=(op>>8)&15,info=op>>12,at=op&255;
            unsigned n=kind==1?(info==0?2:3):(kind==4||kind==8?2:(kind==5||kind==9?3:1));
            if(kind==6||kind==7||kind>=11)return SE_UNWIND_UNSUPPORTED;
            if(j+n>count||at>prolog||at>prev)return SE_UNWIND_BAD_IMAGE;prev=at;
            if(((kind==0||kind==4||kind==5)&&!se_unwind_nv64(info))||
               ((kind==8||kind==9)&&info<6)||(kind==1&&info>1)||
               (kind==3&&!fr)||(kind==10&&info>1))return SE_UNWIND_BAD_IMAGE;
            if(kind==3&&at<=offset)fp_set=1;j+=n;
        }
        if(!depth){
            handler_allowed=!inpro;
            int invalid_frame=0;
            if(fr&&fp_set){uint64_t delta=(fr>>4)*16;invalid_frame=y.r[fr&15]<delta;result_est=y.r[fr&15]-delta;}
            else result_est=y.rsp;
            framebase=result_est;
            if(!inpro){int epi=se_unwind_epilogue64(c,i,f,control,fr,&y,loc?&lp:NULL);
                if(epi<0)return SE_UNWIND_BAD_IMAGE;
                if(epi){*x=y;*est=result_est;*handler_data=0;*handler=0;if(loc)*loc=lp;return SE_UNWIND_OK;}}
            /* At an epilogue RET the frame register may ALREADY hold its
               caller's value (including zero). Only body/prologue reversal
               requires a usable frame base. */
            if(invalid_frame)return SE_UNWIND_BAD_IMAGE;
        }
        for(unsigned j=0;j<count;){
            unsigned op=(unsigned)se_load(c,u+4+2*j,2),kind=(op>>8)&15,info=op>>12,at=op&255;
            unsigned n=kind==1?(info==0?2:3):(kind==4||kind==8?2:(kind==5||kind==9?3:1));
            uint64_t q=0,addr;
            if(inpro&&at>offset){j+=n;continue;}
            if(kind==1||kind==4||kind==5||kind==8||kind==9){q=se_load(c,u+4+2*(j+1),n==2?2:4);if(c->error)return SE_UNWIND_BAD_IMAGE;}
            switch(kind){
            case 0:addr=y.rsp;if(addr>UINT64_MAX-8)return SE_UNWIND_BAD_IMAGE;y.r[info]=se_u64(c,addr);if(loc)lp.integer[info]=addr;y.rsp+=8;break;
            case 1:if(!info)q*=8;if(q&7)return SE_UNWIND_BAD_IMAGE;if(se_unwind_add64(y.rsp,q,&y.rsp))return SE_UNWIND_BAD_IMAGE;break;
            case 2:if(se_unwind_add64(y.rsp,info*8+8,&y.rsp))return SE_UNWIND_BAD_IMAGE;break;
            case 3:if(y.r[fr&15]<(fr>>4)*16u)return SE_UNWIND_BAD_IMAGE;y.rsp=y.r[fr&15]-(fr>>4)*16u;break;
            case 4:case 5:case 8:case 9:
                if(kind==4)q*=8;if(kind==8)q*=16;
                if(se_unwind_add64(framebase,q,&addr))return SE_UNWIND_BAD_IMAGE;
                if(kind==4||kind==5){y.r[info]=se_u64(c,addr);if(loc)lp.integer[info]=addr;}
                else{uint8_t*v=se_ptr(c,addr,16,0);if(!v)return SE_UNWIND_BAD_IMAGE;memcpy(y.xmm[info],v,16);if(loc)lp.floating[info]=addr;}break;
            case 10:
                if(se_unwind_add64(y.rsp,info?8:0,&addr)||addr>UINT64_MAX-32)return SE_UNWIND_BAD_IMAGE;
                y.rip=se_u64(c,addr);y.rsp=se_u64(c,addr+24);machine=1;break;
            }
            if(c->error)return SE_UNWIND_BAD_IMAGE;j+=n;
        }
        uint64_t ha=u+bytes;
        if(fl&4){
            if(++depth>32||!se_ptr(c,ha,12,0))return SE_UNWIND_BAD_IMAGE;
            f.begin=se_u32(c,ha);f.end=se_u32(c,ha+4);f.unwind=se_u32(c,ha+8);
            if(f.begin>=f.end)return SE_UNWIND_BAD_IMAGE;continue;
        }
        if((fl&3)&&handler_allowed){uint32_t hr=se_u32(c,ha);
            if(c->error||!hr||i->image_base>UINT64_MAX-hr)return SE_UNWIND_BAD_IMAGE;
            result_h=i->image_base+hr;result_hd=ha+4;}
        break;
    }
    if(!machine){if(y.rsp>UINT64_MAX-8)return SE_UNWIND_BAD_IMAGE;y.rip=se_u64(c,y.rsp);if(c->error)return SE_UNWIND_BAD_IMAGE;y.rsp+=8;}
    y.r[4]=y.rsp;*x=y;*est=result_est;*handler_data=result_hd;*handler=result_h;if(loc)*loc=lp;return 0;
}
static inline int se_unwind_codes64(SeCpu*c,const SeUnwindImage64*i,SeRuntimeFunction64 f,uint64_t control,SeContext64*x,uint64_t*est,uint64_t*hd,uint64_t*h){
    return se_unwind_codes_ex64(c,i,f,control,x,est,hd,h,NULL);
}
/* UNW_FLAG_EHANDLER|UHANDLER of the LAST record of the (possibly chained) UNWIND_INFO:
 * the language-handler payload only exists on the unchained tail. Returns <0 on a bad image. */
static inline int se_unwind_final_handler_flags64(SeCpu*c,uint64_t image_base,SeRuntimeFunction64 f){
    for(unsigned depth=0;depth<=32;depth++){
        if(!f.unwind||(uint64_t)f.unwind>UINT64_MAX-image_base)return -1;
        uint64_t u=image_base+f.unwind;uint8_t v=(uint8_t)se_load(c,u,1),count=(uint8_t)se_load(c,u+2,1);
        if(c->error)return -1;
        unsigned fl=v>>3;
        if(!(fl&4))return (int)(fl&3);
        uint64_t ha=(u+4+2*(uint64_t)count+3)&~UINT64_C(3);
        f.begin=se_u32(c,ha);f.end=se_u32(c,ha+4);f.unwind=se_u32(c,ha+8);
        if(c->error||f.begin>=f.end)return -1;
    }
    return -1;
}
static inline int se_rtl_virtual_unwind64(SeCpu*c,const SeUnwindImage64*i,uint64_t control,SeContext64*x,SeUnwindResult64*out){
    SeRuntimeFunction64 f;uint64_t base;int rc=se_rtl_lookup_function_entry64(c,i,control,&f,&base);if(rc)return rc;
    if(control<i->image_base+f.begin||control>=i->image_base+f.end)return SE_UNWIND_BAD_IMAGE;
    uint64_t est=0,hd=0,h=0;rc=se_unwind_codes64(c,i,f,control,x,&est,&hd,&h);if(rc)return rc;
    out->image_base=base;out->function_entry=i->image_base+f.begin;out->establisher_frame=est;out->handler_data=hd;out->language_handler=h;out->is_function_entry=(control==i->image_base+f.begin);return rc;
}
/* RtlVirtualUnwind's leaf-function behavior: no table entry means the return
 * address is at [RSP].  Keep the table-only primitive above distinct so callers
 * can tell a genuine leaf from a corrupt exception directory. */
static inline int se_rtl_virtual_unwind_any64(SeCpu*c,const SeUnwindImage64*i,uint64_t control,SeContext64*x,SeUnwindResult64*out){
    int rc=se_rtl_virtual_unwind64(c,i,control,x,out);if(rc!=SE_UNWIND_NOT_FOUND)return rc;
    if(x->rsp>UINT64_MAX-8)return SE_UNWIND_BAD_IMAGE;x->rip=se_u64(c,x->rsp);if(c->error)return SE_UNWIND_BAD_IMAGE;x->rsp+=8;
    memset(out,0,sizeof *out);return SE_UNWIND_OK;
}
/* Layout is the architectural AMD64 CONTEXT prefix through RIP (0x100 bytes). */
static inline int se_rtl_capture_context64(SeCpu*c,uint64_t dst){
    static const unsigned off[16]={0x78,0x80,0x88,0x90,0x98,0xa0,0xa8,0xb0,0xb8,0xc0,0xc8,0xd0,0xd8,0xe0,0xe8,0xf0};
    se_store(c,dst+0x30,UINT32_C(0x0010000b),4);se_store(c,dst+0x34,c->mxcsr,4);
    for(unsigned k=0;k<16&&!c->error;k++)se_store(c,dst+off[k],c->r[k],8);
    se_store(c,dst+0xf8,c->rip,8);uint8_t*p=se_ptr(c,dst+0x1a0,10*16,1);if(p)memcpy(p,c->xmm+6,10*16);
    return c->error;
}
static inline int se_rtl_capture_stack_back_trace64(SeCpu*c,const SeUnwindImage64*i,uint16_t skip,uint16_t take,uint64_t array,uint16_t*captured){
    SeContext64 x;memset(&x,0,sizeof x);x.rip=c->rip;x.rsp=c->r[4];memcpy(x.r,c->r,sizeof x.r);memcpy(x.xmm,c->xmm,sizeof x.xmm);x.mxcsr=c->mxcsr;
    *captured=0;uint64_t seen[128];unsigned n=0;if(take>128)take=128;
    while(x.rip&&n<128){uint64_t pc=x.rip;for(unsigned k=0;k<n;k++)if(seen[k]==pc)return c->error=SE_TARGET;seen[n++]=pc;
        if(n>skip){if(*captured>=take)break;se_store(c,array+(uint64_t)*captured*8,pc,8);if(c->error)return c->error;++*captured;}
        SeUnwindResult64 u;int rc=se_rtl_virtual_unwind64(c,i,pc,&x,&u);if(rc==SE_UNWIND_NOT_FOUND){uint64_t ret=se_u64(c,x.rsp);if(c->error)return c->error;x.rsp+=8;x.rip=ret;}else if(rc)return c->error=SE_TARGET;
    }
    return c->error;
}
#endif
