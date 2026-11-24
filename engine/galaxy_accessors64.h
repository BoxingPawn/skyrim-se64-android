/* Galaxy64 accessor profile: no native Galaxy backend has been registered.
 * The pinned DLL reads nullable service globals (Apps/Stats/User); registrar
 * first tests the initialized flag. All four return NULL in this profile and
 * leave GetError unchanged. No SDK client, login or service object is invented.
 * Evidence addresses and original caller guards: port/GALAXY-ACCESSORS.md.
 */
#ifndef SE64_GALAXY_ACCESSORS64_H
#define SE64_GALAXY_ACCESSORS64_H
#include "galaxy_unavailable64.h"
enum { SE_GALAXY64_STATS, SE_GALAXY64_APPS,
       SE_GALAXY64_LISTENER_REGISTRAR, SE_GALAXY64_USER };
static inline int se_galaxy_accessor_import64(SeCpu*c,
        const SeGalaxyUnavailable64*s,unsigned api){
 if(c->error)return c->error;
 /* The existing unavailable-backend model admits pre-Init, or its one
  * failed Init. An initialized backend needs real typed service providers. */
 if(!s||!s->base||api>SE_GALAXY64_USER||s->attempts>1||s->failed!=s->attempts)
  return c->error=SE_TARGET;
 /* se_crt_return writes RAX before loading RET, so preflight it first. */
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 return se_crt_return(c,0);
}
/* Offline IStats profile (galaxyfix, default ON in the driver): the original
 * achievement path BSWin32AwardsSystemUtility::slot5 0x141533760 (vtable
 * 0x141acb020, reached via 0x14037b48f/0x140a0d6c9) dereferences Stats()
 * without any initialized test, so a NULL Stats() crashes where the shipped
 * SDK hands out its IStats facade. This object is a stable, read-only,
 * driver-owned guest page: object (vptr) at +0, a full 35-slot IStats vtable
 * at +64 (Galaxy64.dll IStats vtable 0x18095e170 has 35 slots). Every slot is
 * a GENUINE original no-op function that the image already references from a
 * vtable (valid Tier-0/NT indirect targets). No game-visible state changes:
 * no achievement/stat is stored, queued or reported, no listener is called.
 * Init/GetError/LastError/Apps/User/ListenerRegistrar stay unchanged.
 * Evidence: port/GALAXY-ACCESSORS.md. */
#define SE_GALAXY_STATS_OFFLINE_BASE UINT64_C(0xe10001000)
#define SE_GALAXY_STATS_OFFLINE_BYTES 4096u
#define SE_GALAXY_STATS_VTABLE_OFFSET 64u
#define SE_GALAXY_ISTATS_SLOTS 35u
/* c2 00 00 (ret 0): BSWin32AwardsSystemUtility vtable slot 1 (0x141acb028). */
#define SE_GALAXY_STUB_VOID UINT64_C(0x141533720)
/* 33 c0 c3 (xor eax,eax; ret): referenced from vtable cell 0x141acb0b8. */
#define SE_GALAXY_STUB_ZERO UINT64_C(0x141533920)
/* 0f 57 c0 c3 (xorps xmm0,xmm0; ret): vtable-referenced float-zero getter. */
#define SE_GALAXY_STUB_FZERO UINT64_C(0x140140f20)
enum {SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_ZERO,SE_GALAXY_SLOT_FZERO};
/* Galaxy SDK 1.x IStats order. Slots 1/8/10 (RequestUserStatsAndAchievements,
 * SetAchievement, StoreStatsAndAchievements) are the only ones the EXE calls;
 * their callers ignore RAX (void). Value slots return 0/NULL/false/0.0f. */
static const uint8_t se_galaxy_istats_kind64[SE_GALAXY_ISTATS_SLOTS]={
 SE_GALAXY_SLOT_ZERO, /* 0 virtual ~IStats (never called; deletes nothing) */
 SE_GALAXY_SLOT_VOID, /* 1 RequestUserStatsAndAchievements */
 SE_GALAXY_SLOT_ZERO, /* 2 GetStatInt */
 SE_GALAXY_SLOT_FZERO,/* 3 GetStatFloat */
 SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID, /* 4 SetStatInt 5 SetStatFloat 6 UpdateAvgRateStat */
 SE_GALAXY_SLOT_VOID, /* 7 GetAchievement (out params untouched) */
 SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID, /* 8 SetAchievement 9 ClearAchievement 10 Store 11 Reset */
 SE_GALAXY_SLOT_ZERO,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_ZERO,SE_GALAXY_SLOT_VOID, /* 12-15 display name/description (+Copy) */
 SE_GALAXY_SLOT_ZERO,SE_GALAXY_SLOT_ZERO, /* 16-17 IsAchievementVisible(WhileLocked) */
 SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_ZERO,SE_GALAXY_SLOT_VOID, /* 18 RequestLeaderboards 19-20 leaderboard display name */
 SE_GALAXY_SLOT_ZERO,SE_GALAXY_SLOT_ZERO, /* 21-22 sort method / display type */
 SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,
 SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID, /* 23-29 entry requests/getters/score setters */
 SE_GALAXY_SLOT_ZERO, /* 30 GetLeaderboardEntryCount */
 SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID,SE_GALAXY_SLOT_VOID, /* 31-33 Find(OrCreate)Leaderboard RequestUserTimePlayed */
 SE_GALAXY_SLOT_ZERO}; /* 34 GetUserTimePlayed */
static inline uint64_t se_galaxy_istats_stub64(unsigned slot){
 if(slot>=SE_GALAXY_ISTATS_SLOTS)return 0;unsigned k=se_galaxy_istats_kind64[slot];
 return k==SE_GALAXY_SLOT_VOID?SE_GALAXY_STUB_VOID:k==SE_GALAXY_SLOT_FZERO?SE_GALAXY_STUB_FZERO:SE_GALAXY_STUB_ZERO;
}
static inline void se_galaxy_put64(uint8_t*p,uint64_t v){for(unsigned j=0;j<8;++j)p[j]=(uint8_t)(v>>(j*8));}
/* Fill the whole page (rest zero) for guest base `base`. */
static inline void se_galaxy_stats_offline_build64(uint8_t page[SE_GALAXY_STATS_OFFLINE_BYTES],uint64_t base){
 memset(page,0,SE_GALAXY_STATS_OFFLINE_BYTES);se_galaxy_put64(page,base+SE_GALAXY_STATS_VTABLE_OFFSET);
 for(unsigned i=0;i<SE_GALAXY_ISTATS_SLOTS;++i)se_galaxy_put64(page+SE_GALAXY_STATS_VTABLE_OFFSET+8*i,se_galaxy_istats_stub64(i));
}
/* Stats() under the offline profile: same admission as the NULL accessor
 * (pre-Init or the one failed Init), returns the mapped object. */
static inline int se_galaxy_stats_offline_import64(SeCpu*c,const SeGalaxyUnavailable64*s,uint64_t object){
 if(c->error)return c->error;
 if(!s||!s->base||s->attempts>1||s->failed!=s->attempts||!object)return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 return se_crt_return(c,object);
}
#endif
