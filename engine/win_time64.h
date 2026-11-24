/* KERNEL32 time family, independent implementation (no Windows code).
 * Declared profile: the process time zone is UTC with no DST, so
 * GetLocalTime == GetSystemTime and FileTimeToLocalFileTime /
 * LocalFileTimeToFileTime are the identity. SystemTimeToTzSpecificLocalTime
 * only accepts a NULL time zone or a TIME_ZONE_INFORMATION that exactly
 * matches this profile (all biases 0, no transition dates); anything else is
 * an explicit stop. FILETIME is 100 ns since 1601-01-01 UTC
 * (se_filetime_posix); values with the sign bit set are outside the Windows
 * time period and fail with FALSE + LastError 87. Invalid SYSTEMTIME fields
 * fail with FALSE + 87 per the Win32 docs. GetTimeZoneInformation reports
 * the UTC zone (Bias 0, no DST, names "UTC") and TIME_ZONE_ID_UNKNOWN.
 * Deviations: no native AV emulation, VOID functions model RAX=0, and the
 * names/bias text are the UTC profile, not a Windows zone database entry.
 */
#ifndef SE64_WIN_TIME64_H
#define SE64_WIN_TIME64_H
#include "abi.h"
#include "win64.h"
#include "crt_time64.h"
#include "file_attributes64.h"

#define SE_WIN_TIME_MAX_FILETIME UINT64_C(0x7fffffffffffffff)

/* Validate a guest SYSTEMTIME (year,month,dow,day,hour,min,sec,ms as uint16)
 * for the Windows period 1601-01-01 .. 30827-12-31; day-of-week is ignored. */
static inline int se_win_time_systemtime_ok(const unsigned f[8]){
    int64_t year=(int64_t)f[0];
    if(year<1601||year>30827||f[1]<1||f[1]>12)return 0;
    if(f[3]<1||f[3]>se_crt_time_days_in_month(year,f[1]))return 0;
    return f[4]<=23&&f[5]<=59&&f[6]<=59&&f[7]<=999;
}
static inline uint64_t se_win_time_filetime_from_systemtime(const unsigned f[8],uint64_t *out){
    int64_t seconds=se_crt_time_days_from_civil((int64_t)f[0],f[1],f[3])*INT64_C(86400)
        +(int64_t)(f[4]*3600+f[5]*60+f[6]);
    if(!se_filetime_posix(seconds,(long)f[7]*1000000L,out)||*out>SE_WIN_TIME_MAX_FILETIME)return 0;
    return 1;
}
/* Store SYSTEMTIME (8 uint16) from a FILETIME < 2^63; always in range here. */
static inline int se_win_time_store_systemtime(SeCpu *c,uint64_t dest,uint64_t ft){
    uint64_t ticks=ft/UINT64_C(10000000),days=ticks/UINT64_C(86400),rem=ticks%UINT64_C(86400);
    int64_t year;unsigned month,day;
    se_crt_time_civil_from_days((int64_t)days+se_crt_time_days_from_civil(1601,1,1),&year,&month,&day);
    unsigned hour=(unsigned)(rem/3600),minute=(unsigned)(rem/60%60),second=(unsigned)(rem%60),
        millis=(unsigned)(ft%UINT64_C(10000000)/UINT64_C(10000));
    se_store(c,dest+0,(uint64_t)(uint32_t)year,2);se_store(c,dest+2,month,2);
    se_store(c,dest+4,(unsigned)((days+1)%7),2); /* 1601-01-01 is a Monday */
    se_store(c,dest+6,day,2);se_store(c,dest+8,hour,2);se_store(c,dest+10,minute,2);
    se_store(c,dest+12,second,2);se_store(c,dest+14,millis,2);
    return c->error;
}
static inline int se_win_time_read_systemtime(SeCpu *c,uint64_t address,unsigned f[8]){
    for(unsigned i=0;i<8;++i){f[i]=(unsigned)se_load(c,address+2*i,2);if(c->error)return c->error;}
    return SE_OK;
}

/* VOID GetLocalTime(LPSYSTEMTIME): UTC profile == GetSystemTime. RAX model 0. */
static inline int se_get_local_time_import(SeCpu *c,SeWallMilli64 provider,void *state){
    uint64_t dest=se_winarg(c,0);if(c->error)return c->error;
    if(!dest)return c->error=SE_TARGET; /* native faults on NULL; not modeled */
    if(!se_ptr(c,dest,16,1))return c->error;
    uint64_t seconds;uint32_t millis;
    if(!provider||!provider(state,&seconds,&millis)||millis>999)return c->error=SE_TARGET;
    uint64_t ft;
    if(seconds>SE_WALL_TIME64_MAX||!se_filetime_posix((int64_t)seconds,(long)millis*1000000L,&ft)
        ||ft>SE_WIN_TIME_MAX_FILETIME)return c->error=SE_TARGET; /* never fabricate */
    int rc=se_win_time_store_systemtime(c,dest,ft);if(rc)return rc;
    return c->error?c->error:se_crt_return(c,0);
}
/* BOOL SystemTimeToFileTime(const SYSTEMTIME*,LPFILETIME). */
static inline int se_system_time_to_file_time_import(SeCpu *c){
    uint64_t source=se_winarg(c,0),dest=se_winarg(c,1);if(c->error)return c->error;
    if(!source||!dest)return c->error=SE_TARGET;
    if(!se_ptr(c,source,16,0)||!se_ptr(c,dest,8,1))return c->error;
    unsigned f[8];int rc=se_win_time_read_systemtime(c,source,f);if(rc)return rc;
    uint64_t ft;
    if(!se_win_time_systemtime_ok(f)||!se_win_time_filetime_from_systemtime(f,&ft)){
        se_win_error(c,87);return c->error?c->error:se_crt_return(c,0);
    }
    se_store(c,dest,ft,8);return c->error?c->error:se_crt_return(c,1);
}
/* BOOL FileTimeToSystemTime(const FILETIME*,LPSYSTEMTIME). */
static inline int se_file_time_to_system_time_import(SeCpu *c){
    uint64_t source=se_winarg(c,0),dest=se_winarg(c,1);if(c->error)return c->error;
    if(!source||!dest)return c->error=SE_TARGET;
    if(!se_ptr(c,source,8,0)||!se_ptr(c,dest,16,1))return c->error;
    uint64_t ft=se_load(c,source,8);if(c->error)return c->error;
    if(ft>SE_WIN_TIME_MAX_FILETIME){se_win_error(c,87);return se_crt_return(c,0);}
    int rc=se_win_time_store_systemtime(c,dest,ft);if(rc)return rc;
    return c->error?c->error:se_crt_return(c,1);
}
/* BOOL FileTimeToLocalFileTime(const FILETIME*,LPFILETIME): UTC identity. */
static inline int se_file_time_to_local_file_time_import(SeCpu *c){
    uint64_t source=se_winarg(c,0),dest=se_winarg(c,1);if(c->error)return c->error;
    if(!source||!dest)return c->error=SE_TARGET;
    if(!se_ptr(c,source,8,0)||!se_ptr(c,dest,8,1))return c->error;
    uint64_t ft=se_load(c,source,8);if(c->error)return c->error;
    se_store(c,dest,ft,8);return c->error?c->error:se_crt_return(c,1);
}
/* BOOL LocalFileTimeToFileTime(const FILETIME*,LPFILETIME): UTC identity. */
static inline int se_local_file_time_to_file_time_import(SeCpu *c){
    return se_file_time_to_local_file_time_import(c);
}
/* LONG CompareFileTime(const FILETIME*,const FILETIME*): -1/0/1. */
static inline int se_compare_file_time_import(SeCpu *c){
    uint64_t left=se_winarg(c,0),right=se_winarg(c,1);if(c->error)return c->error;
    if(!left||!right)return c->error=SE_TARGET;
    if(!se_ptr(c,left,8,0)||!se_ptr(c,right,8,0))return c->error;
    uint64_t a=se_load(c,left,8),b=se_load(c,right,8);if(c->error)return c->error;
    return se_crt_return(c,a<b?UINT64_MAX:(a>b?1:0));
}
/* BOOL SystemTimeToTzSpecificLocalTime(TIME_ZONE_INFORMATION*,SYSTEMTIME*,
 * SYSTEMTIME*): identity under the UTC profile. */
static inline int se_system_time_to_tz_specific_local_time_import(SeCpu *c){
    uint64_t zone=se_winarg(c,0),universal=se_winarg(c,1),local=se_winarg(c,2);if(c->error)return c->error;
    if(!universal||!local)return c->error=SE_TARGET;
    if(zone){
        if(!se_ptr(c,zone,172,0))return c->error;
        int32_t bias=(int32_t)se_load(c,zone,4),std_bias=(int32_t)se_load(c,zone+84,4),
                dst_bias=(int32_t)se_load(c,zone+168,4);
        unsigned std_month=(unsigned)se_load(c,zone+70,2),dst_month=(unsigned)se_load(c,zone+154,2);
        if(c->error)return c->error;
        if(bias||std_bias||dst_bias||std_month||dst_month)return c->error=SE_TARGET; /* not the UTC profile */
    }
    if(!se_ptr(c,universal,16,0)||!se_ptr(c,local,16,1))return c->error;
    unsigned f[8];int rc=se_win_time_read_systemtime(c,universal,f);if(rc)return rc;
    if(!se_win_time_systemtime_ok(f)){se_win_error(c,87);return se_crt_return(c,0);}
    for(unsigned i=0;i<16;++i){uint8_t byte=(uint8_t)se_load(c,universal+i,1);if(c->error)return c->error;
        se_store(c,local+i,byte,1);}
    return c->error?c->error:se_crt_return(c,1);
}
/* DWORD GetTimeZoneInformation(TIME_ZONE_INFORMATION*): UTC zone,
 * TIME_ZONE_ID_UNKNOWN (no DST in this profile). */
static inline int se_get_time_zone_information_import(SeCpu *c){
    uint64_t dest=se_winarg(c,0);if(c->error)return c->error;
    if(!dest)return c->error=SE_TARGET;
    uint8_t *out=se_ptr(c,dest,172,1);if(!out)return c->error;
    memset(out,0,172);
    out[0]=out[1]=out[2]=out[3]=0; /* Bias = 0 minutes */
    static const uint16_t name[4]={'U','T','C',0}; /* L"UTC" */
    for(unsigned i=0;i<4;++i){out[4+2*i]=(uint8_t)(name[i]&0xff);out[5+2*i]=(uint8_t)(name[i]>>8);}
    for(unsigned i=0;i<4;++i){out[88+2*i]=(uint8_t)(name[i]&0xff);out[89+2*i]=(uint8_t)(name[i]>>8);}
    /* StandardDate/DaylightDate stay zero (wMonth 0 = no transition); biases 0. */
    return c->error?c->error:se_crt_return(c,0);
}
#endif
