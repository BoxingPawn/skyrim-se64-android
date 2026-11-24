/* UCRT time family, independent implementation (no Windows code).
 * Declared profile: the process time zone is UTC with no DST, so local == UTC;
 * _localtime64/_localtime64_s therefore equal _gmtime64/_gmtime64_s and
 * FileTime<->LocalFileTime conversions are the identity. Accepted __time64_t
 * range is 0 .. SE_WALL_TIME64_MAX (end of 3000 UTC), matching the UCRT
 * "1970-01-01 .. 3000-12-31 23:59:59" window; outside it UCRT returns
 * NULL/EINVAL and that is modeled as a value failure, not a fake success.
 * Deviations from UCRT: guest errno is not updated (no per-thread _errno()
 * cell is mapped by this header) and the invalid-parameter handler is not
 * invoked; NULL buffer pointers for the void _ftime64 stop explicitly.
 * The per-thread static struct tm of _gmtime64/_localtime64 lives in guest
 * memory; the caller maps its address through SeCrtTime64.
 */
#ifndef SE64_CRT_TIME64_H
#define SE64_CRT_TIME64_H
#include <time.h>
#include "abi.h"
#include "wall_time64.h"

typedef struct { uint64_t tm_gmt; uint64_t tm_local; } SeCrtTime64;

/* Wall clock with milliseconds (separate from the seconds-only SeWallTime64). */
typedef int (*SeWallMilli64)(void *,uint64_t *,uint32_t *);
static inline int se_posix_wall_milli64(void *unused,uint64_t *seconds,uint32_t *millis){
    (void)unused;struct timespec t;
    if(clock_gettime(CLOCK_REALTIME,&t)||t.tv_sec<0||t.tv_nsec<0||t.tv_nsec>=1000000000
        ||(uint64_t)t.tv_sec>SE_WALL_TIME64_MAX)return 0;
    *seconds=(uint64_t)t.tv_sec;*millis=(uint32_t)(t.tv_nsec/1000000);return 1;
}

/* days since 1970-01-01 from a civil date (proleptic Gregorian, valid 1601..3000+) */
static inline int64_t se_crt_time_days_from_civil(int64_t y,unsigned m,unsigned d){
    y-=m<=2;int64_t era=(y>=0?y:y-399)/400;unsigned yoe=(unsigned)(y-era*400);
    unsigned doy=(153u*(m+(m>2?-3u:9u))+2u)/5u+d-1u;
    unsigned doe=yoe*365u+yoe/4u-yoe/100u+doy;
    return era*146097+(int64_t)doe-INT64_C(719468);
}
static inline void se_crt_time_civil_from_days(int64_t z,int64_t *y,unsigned *m,unsigned *d){
    z+=INT64_C(719468);int64_t era=(z>=0?z:z-146096)/146097;
    unsigned doe=(unsigned)(z-era*146097);
    unsigned yoe=(doe-doe/1460u+doe/36524u-doe/146096u)/365u;
    int64_t yy=(int64_t)yoe+era*400;
    unsigned doy=doe-(365u*yoe+yoe/4u-yoe/100u);
    unsigned mp=(5u*doy+2u)/153u;
    *d=doy-(153u*mp+2u)/5u+1u;*m=mp<10u?mp+3u:mp-9u;*y=yy+(*m<=2u);
}
static inline unsigned se_crt_time_days_in_month(int64_t y,unsigned m){
    static const unsigned t[13]={0,31,28,31,30,31,30,31,31,30,31,30,31};
    if(m<1u||m>12u)return 0;
    if(m==2u&&(y%4==0&&(y%100!=0||y%400==0)))return 29;
    return t[m];
}

/* struct tm (UCRT layout: 9 int32, no gmtoff/zone): seconds -> guest memory. */
static inline int se_crt_time_store_tm(SeCpu *c,uint64_t address,uint64_t seconds){
    int64_t days=(int64_t)(seconds/UINT64_C(86400)),rem=(int64_t)(seconds%UINT64_C(86400));
    int64_t year;unsigned month,day;se_crt_time_civil_from_days(days,&year,&month,&day);
    int wday=(int)(((days%7)+7+4)%7); /* 1970-01-01 is a Thursday */
    int yday=(int)(days-se_crt_time_days_from_civil(year,1,1));
    se_store(c,address+0,(uint64_t)(uint32_t)(rem%60),4);
    se_store(c,address+4,(uint64_t)(uint32_t)((rem/60)%60),4);
    se_store(c,address+8,(uint64_t)(uint32_t)(rem/3600),4);
    se_store(c,address+12,(uint64_t)day,4);
    se_store(c,address+16,(uint64_t)(month-1),4);
    se_store(c,address+20,(uint64_t)(uint32_t)(year-1900),4);
    se_store(c,address+24,(uint64_t)(uint32_t)wday,4);
    se_store(c,address+28,(uint64_t)(uint32_t)yday,4);
    se_store(c,address+32,0,4); /* tm_isdst: UTC profile, never in DST */
    return c->error;
}

/* errno_t _gmtime64_s(struct tm*,const __time64_t*): 0 or EINVAL(22).
 * NULL arguments return EINVAL; guest errno/handler not modeled. */
static inline int se_gmtime64_s_import64(SeCpu *c){
    uint64_t tm=se_winarg(c,0),source=se_winarg(c,1);if(c->error)return c->error;
    if(!tm||!source)return se_crt_return(c,22);
    if(!se_ptr(c,tm,36,1)||!se_ptr(c,source,8,0))return c->error;
    uint64_t seconds=se_load(c,source,8);if(c->error)return c->error;
    if(seconds>SE_WALL_TIME64_MAX)return se_crt_return(c,22);
    int rc=se_crt_time_store_tm(c,tm,seconds);if(rc)return rc;
    return se_crt_return(c,0);
}
/* struct tm* _gmtime64(const __time64_t*): NULL on NULL pointer/bad value. */
static inline int se_gmtime64_import64(SeCpu *c,const SeCrtTime64 *s){
    uint64_t source=se_winarg(c,0);if(c->error)return c->error;
    if(!source)return se_crt_return(c,0);
    if(!se_ptr(c,source,8,0))return c->error;
    uint64_t seconds=se_load(c,source,8);if(c->error)return c->error;
    if(seconds>SE_WALL_TIME64_MAX)return se_crt_return(c,0);
    if(!s||!s->tm_gmt)return c->error=SE_TARGET; /* per-thread tm not mapped */
    if(!se_ptr(c,s->tm_gmt,36,1))return c->error;
    int rc=se_crt_time_store_tm(c,s->tm_gmt,seconds);if(rc)return rc;
    return se_crt_return(c,s->tm_gmt);
}
/* struct tm* _localtime64(const __time64_t*): UTC profile == _gmtime64. */
static inline int se_localtime64_import64(SeCpu *c,const SeCrtTime64 *s){
    uint64_t source=se_winarg(c,0);if(c->error)return c->error;
    if(!source)return se_crt_return(c,0);
    if(!se_ptr(c,source,8,0))return c->error;
    uint64_t seconds=se_load(c,source,8);if(c->error)return c->error;
    if(seconds>SE_WALL_TIME64_MAX)return se_crt_return(c,0);
    if(!s||!s->tm_local)return c->error=SE_TARGET;
    if(!se_ptr(c,s->tm_local,36,1))return c->error;
    int rc=se_crt_time_store_tm(c,s->tm_local,seconds);if(rc)return rc;
    return se_crt_return(c,s->tm_local);
}
/* errno_t _localtime64_s(struct tm*,const __time64_t*): UTC profile == _gmtime64_s. */
static inline int se_localtime64_s_import64(SeCpu *c){
    return se_gmtime64_s_import64(c);
}
/* __time64_t _mkgmtime64(struct tm*): seconds, or -1 on any invalid field.
 * Valid: 1970..3000, mon 0..11, day within the month, h<=23 m<=59 s<=59. */
static inline int se_mkgmtime64_import64(SeCpu *c){
    uint64_t tm=se_winarg(c,0);if(c->error)return c->error;
    if(!tm)return se_crt_return(c,UINT64_MAX);
    if(!se_ptr(c,tm,36,0))return c->error;
    int32_t v[9];for(unsigned i=0;i<9;++i){v[i]=(int32_t)se_load(c,tm+4*i,4);if(c->error)return c->error;}
    int64_t year=(int64_t)v[5]+1900;
    if(v[0]<0||v[0]>59||v[1]<0||v[1]>59||v[2]<0||v[2]>23||v[3]<1||v[4]<0||v[4]>11
        ||year<1970||year>3000)return se_crt_return(c,UINT64_MAX);
    if((unsigned)v[3]>se_crt_time_days_in_month(year,(unsigned)v[4]+1))return se_crt_return(c,UINT64_MAX);
    int64_t seconds=se_crt_time_days_from_civil(year,(unsigned)v[4]+1,(unsigned)v[3])*INT64_C(86400)
        +(int64_t)(v[2]*3600+v[1]*60+v[0]);
    if(seconds<0||(uint64_t)seconds>SE_WALL_TIME64_MAX)return se_crt_return(c,UINT64_MAX);
    return se_crt_return(c,(uint64_t)seconds);
}
/* void _ftime64(struct __timeb64*): time(8), millitm(2), timezone(2)=minutes
 * west of UTC (0 here), dstflag(2)=0. RAX model value is 0. */
static inline int se_ftime64_import64(SeCpu *c,SeWallMilli64 provider,void *state){
    uint64_t dest=se_winarg(c,0);if(c->error)return c->error;
    if(!dest)return c->error=SE_TARGET; /* native faults; UCRT handler not modeled */
    if(!se_ptr(c,dest,16,1))return c->error;
    uint64_t seconds;uint32_t millis;
    if(!provider||!provider(state,&seconds,&millis)||millis>999||seconds>SE_WALL_TIME64_MAX)
        return c->error=SE_TARGET; /* never fabricate a clock value */
    se_store(c,dest,seconds,8);se_store(c,dest+8,millis,2);
    se_store(c,dest+10,0,2);se_store(c,dest+12,0,2);
    return c->error?c->error:se_crt_return(c,0);
}

/* size_t strftime(char*,size_t,const char*,const struct tm*) in the "C" locale.
 * Supported conversions: %a %A %b %B %c %d %h %H %I %j %m %M %p %S %U %w %W
 * %x %X %y %Y %Z %%. MS "C" locale: %c=%m/%d/%y %H:%M:%S, %x=%m/%d/%y,
 * %X=%H:%M:%S; %Z emits nothing (no time zone defined in this profile).
 * Any other conversion stops explicitly (outside profile, never guessed).
 * Buffer too small returns 0 with the buffer untouched (contents are
 * indeterminate on Windows; writing nothing is the conservative model). */
static inline int se_crt_time_append(char *out,size_t cap,size_t *len,const char *s){
    while(*s){if(*len>=cap)return 0;out[(*len)++]=*s++;}return 1;
}
static inline int se_crt_time_number(char *out,size_t cap,size_t *len,unsigned width,char pad,long value){
    char tmp[24];unsigned n=0,pads;
    do{tmp[n++]=(char)('0'+value%10);value/=10;}while(value);
    for(pads=width>n?width-n:0;pads;--pads){if(*len>=cap)return 0;out[(*len)++]=pad;}
    while(n){if(*len>=cap)return 0;out[(*len)++]=tmp[--n];}
    return 1;
}
static inline int se_strftime_import64(SeCpu *c){
    static const char *days3[7]={"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
    static const char *days7[7]={"Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"};
    static const char *mons3[12]={"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    static const char *mons7[12]={"January","February","March","April","May","June","July","August",
        "September","October","November","December"};
    uint64_t dest=se_winarg(c,0),maxsize=se_winarg(c,1),format=se_winarg(c,2),tm=se_winarg(c,3);
    if(c->error)return c->error;
    if(!dest||!format||!tm)return c->error=SE_TARGET; /* invalid-parameter path not modeled */
    if(!maxsize)return se_crt_return(c,0); /* zero-size buffer: 0, nothing written */
    char spec[4097];unsigned n=0;
    for(;n<sizeof(spec)-1;++n){uint8_t ch=(uint8_t)se_load(c,format+n,1);if(c->error)return c->error;
        spec[n]=(char)ch;if(!ch)break;}
    if(n==sizeof(spec)-1)return c->error=SE_TARGET; /* unbounded format string */
    int32_t v[9];for(unsigned i=0;i<9;++i){v[i]=(int32_t)se_load(c,tm+4*i,4);if(c->error)return c->error;}
    char out[4096];size_t len=0,fit=(size_t)(maxsize>sizeof(out)?sizeof(out):maxsize);
    if(fit)fit-=1; /* room for the terminator */
    int ok=1,big=0;
    for(unsigned i=0;spec[i];){
        char ch=spec[i++];
        if(ch!='%'){if(len>=fit){ok=0;break;}out[len++]=ch;continue;}
        char conv=spec[i++];
        if(!conv)return c->error=SE_TARGET; /* trailing '%' */
        long y=v[5]+1900,h12=v[2]%12;if(!h12)h12=12;
        int wd=v[6]<0?((v[6]%7)+7)%7:(v[6]%7);
        switch(conv){
        case 'a':ok=se_crt_time_append(out,fit,&len,days3[wd]);break;
        case 'A':ok=se_crt_time_append(out,fit,&len,days7[wd]);break;
        case 'b':case 'h':ok=v[4]>=0&&v[4]<12?se_crt_time_append(out,fit,&len,mons3[v[4]]):0;break;
        case 'B':ok=v[4]>=0&&v[4]<12?se_crt_time_append(out,fit,&len,mons7[v[4]]):0;break;
        case 'c':ok=se_crt_time_number(out,fit,&len,2,'0',v[4]+1)&&se_crt_time_append(out,fit,&len,"/")
                     &&se_crt_time_number(out,fit,&len,2,'0',v[3])&&se_crt_time_append(out,fit,&len,"/")
                     &&se_crt_time_number(out,fit,&len,2,'0',v[5]%100)
                     &&se_crt_time_append(out,fit,&len," ")&&se_crt_time_number(out,fit,&len,2,'0',v[2])
                     &&se_crt_time_append(out,fit,&len,":")&&se_crt_time_number(out,fit,&len,2,'0',v[1])
                     &&se_crt_time_append(out,fit,&len,":")&&se_crt_time_number(out,fit,&len,2,'0',v[0]);break;
        case 'd':ok=se_crt_time_number(out,fit,&len,2,'0',v[3]);break;
        case 'H':ok=se_crt_time_number(out,fit,&len,2,'0',v[2]);break;
        case 'I':ok=se_crt_time_number(out,fit,&len,2,'0',h12);break;
        case 'j':ok=se_crt_time_number(out,fit,&len,3,'0',v[7]+1);break;
        case 'm':ok=se_crt_time_number(out,fit,&len,2,'0',v[4]+1);break;
        case 'M':ok=se_crt_time_number(out,fit,&len,2,'0',v[1]);break;
        case 'p':ok=se_crt_time_append(out,fit,&len,v[2]<12?"AM":"PM");break;
        case 'S':ok=se_crt_time_number(out,fit,&len,2,'0',v[0]);break;
        case 'U':ok=se_crt_time_number(out,fit,&len,2,'0',(v[7]+7-wd)/7);break;
        case 'w':ok=se_crt_time_number(out,fit,&len,1,'0',wd);break;
        case 'W':ok=se_crt_time_number(out,fit,&len,2,'0',(v[7]+7-((wd+6)%7))/7);break;
        case 'x':ok=se_crt_time_number(out,fit,&len,2,'0',v[4]+1)&&se_crt_time_append(out,fit,&len,"/")
                     &&se_crt_time_number(out,fit,&len,2,'0',v[3])&&se_crt_time_append(out,fit,&len,"/")
                     &&se_crt_time_number(out,fit,&len,2,'0',v[5]%100);break;
        case 'X':ok=se_crt_time_number(out,fit,&len,2,'0',v[2])&&se_crt_time_append(out,fit,&len,":")
                     &&se_crt_time_number(out,fit,&len,2,'0',v[1])&&se_crt_time_append(out,fit,&len,":")
                     &&se_crt_time_number(out,fit,&len,2,'0',v[0]);break;
        case 'y':ok=se_crt_time_number(out,fit,&len,2,'0',((v[5]%100)+100)%100);break;
        case 'Y':ok=se_crt_time_number(out,fit,&len,1,'0',y);break;
        case 'Z':break; /* no time zone name defined: no characters */
        case '%':ok=se_crt_time_append(out,fit,&len,"%");break;
        default:return c->error=SE_TARGET; /* unsupported conversion */
        }
        if(!ok)break;
    }
    if(!ok&&maxsize-1>fit){big=1;} /* expansion beyond the 4 KiB model window */
    if(big||c->error)return c->error=SE_TARGET;
    if(!ok)return se_crt_return(c,0); /* buffer too small: untouched */
    uint8_t *write=se_ptr(c,dest,len+1,1);if(!write)return c->error;
    memcpy(write,out,len);write[len]=0;
    return se_crt_return(c,len);
}
#endif
