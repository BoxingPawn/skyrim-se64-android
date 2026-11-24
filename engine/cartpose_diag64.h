/* Opt-in, bounded dispatch-boundary observations for the pinned GOG image.
 * No guest writes, callbacks, error delivery, pose changes or clock scaling.
 * Names describe static registrations/RTTI, not observed execution or coverage.
 * Import/dispatcher re-entry can produce multiple observations per guest call.
 */
#ifndef SE64_CARTPOSE_DIAG64_H
#define SE64_CARTPOSE_DIAG64_H
#include "runtime.h"
#include "physics_capture64.h"
#include "fn_capture64.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { SE_CP_VM_ACTOR64=1, SE_CP_ACTOR64, SE_CP_PROCESS64,
       SE_CP_GRAPH64, SE_CP_DB64, SE_CP_BEHAVIOR64, SE_CP_VM_QUEST64, SE_CP_QUEST64, SE_CP_HKLOAD64, SE_CP_HKFORMAT64, SE_CP_PHYSICS64, SE_CP_PATH64, SE_CP_POSE64 };
typedef struct { uint64_t target; const char *name; unsigned kind; } SeCartPosePoint64;
static const SeCartPosePoint64 se_cartpose_points64[] = {
 {UINT64_C(0x1402ff1a0),"Pose_NiTransform_compose",SE_CP_POSE64},
 {UINT64_C(0x140d39ef0),"Pose_transform_bounds",SE_CP_POSE64},
 {UINT64_C(0x140d46c20),"Pose_NiSkin_bounds",SE_CP_POSE64},
 {UINT64_C(0x70050010e0),"Pose_Context_Map",SE_CP_POSE64},
 {UINT64_C(0x70050010f0),"Pose_Context_Unmap",SE_CP_POSE64},
 {UINT64_C(0x1403f0f90),"Tether_update_rotation",SE_CP_POSE64},
 {UINT64_C(0x1403f13d0),"Tether_create_from_refs",SE_CP_POSE64},
 {UINT64_C(0x1403f17a0),"Tether_bind_nodes",SE_CP_POSE64},
 {UINT64_C(0x1409eb1d0),"papyrus_PlayIdle",SE_CP_VM_ACTOR64},
 {UINT64_C(0x1409ec5f0),"papyrus_SetVehicle",SE_CP_VM_ACTOR64},
 {UINT64_C(0x140a2f020),"papyrus_Is3DLoaded",SE_CP_VM_ACTOR64},
 {UINT64_C(0x140a2d970),"papyrus_TetherToHorse",SE_CP_VM_ACTOR64},
 {UINT64_C(0x1409fc700),"PlayIdle_actor_check",SE_CP_ACTOR64},
 {UINT64_C(0x14069b2b0),"SetVehicle_actor_handle",SE_CP_ACTOR64},
 {UINT64_C(0x1406e00a0),"PlayIdle_process_check",SE_CP_PROCESS64},
 {UINT64_C(0x140ba9620),"HkxDB_DBData_load",SE_CP_DB64},
 {UINT64_C(0x140ba9d60),"HkxDB_ProjectDBData_acquire",SE_CP_DB64},
 {UINT64_C(0x140bb6710),"BShkb_graph_load",SE_CP_GRAPH64},
 {UINT64_C(0x140bb86e0),"BShkb_graph_has_data",SE_CP_GRAPH64},
 {UINT64_C(0x140bb8720),"BShkb_graph_slot_10",SE_CP_GRAPH64},
 {UINT64_C(0x140bb8bf0),"BShkb_graph_slot_30",SE_CP_GRAPH64},
 {UINT64_C(0x140ab3350),"hkbBehaviorGraph_update",SE_CP_BEHAVIOR64},
 {UINT64_C(0x140ab48c0),"hkbBehaviorGraph_generate",SE_CP_BEHAVIOR64},
 {UINT64_C(0x140a48aa0),"papyrus_SetCurrentStageID",SE_CP_VM_QUEST64},
 {UINT64_C(0x140a4b4a0),"papyrus_GetCurrentStageID",SE_CP_VM_QUEST64},
 {UINT64_C(0x1403c9e40),"quest_stage_request",SE_CP_QUEST64},
 {UINT64_C(0x140c11eb0),"hkserialize_load_resource",SE_CP_HKLOAD64},
 {UINT64_C(0x140c129e0),"hkserialize_detect_format",SE_CP_HKFORMAT64},
 {UINT64_C(0x140c23900),"HkxDB_load_typed_contents",SE_CP_DB64},
 {UINT64_C(0x1409ea030),"papyrus_GetCurrentPackage",SE_CP_VM_ACTOR64},
 {UINT64_C(0x14066edf0),"Actor_GetCurrentPackage",SE_CP_ACTOR64},
 {UINT64_C(0x140ed6120),"CharRigidBody_GetLinearVelocity",SE_CP_PHYSICS64},
 {UINT64_C(0x140ed6160),"CharRigidBody_SetLinearVelocity",SE_CP_PHYSICS64},
 {UINT64_C(0x1411e99a0),"BSPathBuilder_build",SE_CP_PATH64},
 {UINT64_C(0x1411ea610),"BSPathBuilder_select",SE_CP_PATH64},
 {UINT64_C(0x1411ea8f0),"BSPathBuilder_smooth",SE_CP_PATH64},
 {UINT64_C(0x14121d150),"BSPathSmoother_search",SE_CP_PATH64},
 {UINT64_C(0x14121d300),"BSPathSmoother_search_aux",SE_CP_PATH64},
 {UINT64_C(0x1411b9be0),"PathManager_publish",SE_CP_PATH64},
 {UINT64_C(0x1404d01f0),"Pathing_slot08",SE_CP_PATH64},
 {UINT64_C(0x1411bf900),"Path_route_candidate",SE_CP_PATH64},
 {UINT64_C(0x1411bfc00),"Path_route_candidate_aux",SE_CP_PATH64},
 {UINT64_C(0x1411b8f00),"PathManager_result",SE_CP_PATH64},
 {UINT64_C(0x1411b8a80),"PathManager_request",SE_CP_PATH64},
 {UINT64_C(0x1411b1330),"PathRequest_validate",SE_CP_PATH64},
 {UINT64_C(0x1411a3f40),"PathRay_direct",SE_CP_PATH64},
 {UINT64_C(0x1411f04f0),"PathRay_walk",SE_CP_PATH64},
 {UINT64_C(0x1412244a0),"PathSearch_wrapper",SE_CP_PATH64},
 {UINT64_C(0x141224ea0),"PathSearch_inner",SE_CP_PATH64},
 {UINT64_C(0x1411eb030),"PathSmooth_range",SE_CP_PATH64},
 {UINT64_C(0x1411eba60),"PathSmooth_attempt",SE_CP_PATH64},
 {UINT64_C(0x1411ec740),"PathSmooth_fallback",SE_CP_PATH64},
 {UINT64_C(0x1411eab90),"PathSmooth_group",SE_CP_PATH64},
 {UINT64_C(0x1411e9d30),"PathSmooth_inplace",SE_CP_PATH64},
 {UINT64_C(0x1411ea7b0),"PathSmooth_all",SE_CP_PATH64},
 {UINT64_C(0x1411e9520),"PathBuild_task",SE_CP_PATH64},
 {UINT64_C(0x1404f2300),"PathBuild_sync",SE_CP_PATH64},
 {UINT64_C(0x14119eb60),"PathBuild_inline",SE_CP_PATH64},
 {UINT64_C(0x1404723e0),"PathSupplied_Patrol_update",SE_CP_PATH64},
 {UINT64_C(0x140474460),"PathSupplied_Patrol_static",SE_CP_PATH64},
 {UINT64_C(0x1404751f0),"PathSupplied_Patrol_append_refs",SE_CP_PATH64},
 {UINT64_C(0x1411a3740),"PathSupplied_list_to_spline",SE_CP_PATH64},
 {UINT64_C(0x14077f6f0),"PathSupplied_set_goal",SE_CP_PATH64},
 {UINT64_C(0x1411a3a10),"PathSupplied_reconstruct_request",SE_CP_PATH64}
};
#define SE_CARTPOSE_POINTS64 (sizeof se_cartpose_points64 / sizeof se_cartpose_points64[0])
typedef struct { uint64_t seen[SE_CARTPOSE_POINTS64]; } SeCartPoseCounts64;
typedef struct {
 uint64_t args[4], caller, rsp, return_pc, sequence;
 unsigned point; int return_valid;
} SeCartPoseFrame64;

static inline int se_cartpose_mode64(const char *value) {
 return value && value[0]=='1' && value[1]=='\0';
}
static inline int se_cartpose_enabled64(void) {
 static _Thread_local int mode=-1;
 if(mode<0)mode=se_cartpose_mode64(getenv("SE64_CARTPOSE_DIAG"));
 return mode;
}
/* Exact full-width target matching; no range heuristic. */
static inline int se_cartpose_point64(uint64_t target) {
 for(unsigned i=0;i<SE_CARTPOSE_POINTS64;++i)
  if(se_cartpose_points64[i].target==target)return (int)i;
 return -1;
}
/* First 32 and powers of two thereafter, separately for each thread/point.
 * Saturation never wraps back into the initial sample window. */
static inline int se_cartpose_sample64(SeCartPoseCounts64 *counts,unsigned point,uint64_t *sequence) {
 if(!counts||!sequence||point>=SE_CARTPOSE_POINTS64)return 0;
 uint64_t n=counts->seen[point];
 if(n==UINT64_MAX)return 0;
 n++;counts->seen[point]=n;*sequence=n;
 return n<=32 || !(n&(n-1));
}
/* Route boundaries have a larger finite initial window per thread/point.
 * This is a sampling budget, not a statement about complete call coverage. */
static inline int se_cartpose_route_sample64(SeCartPoseCounts64 *counts,unsigned point,uint64_t *sequence) {
 if(!counts||!sequence||point>=SE_CARTPOSE_POINTS64)return 0;
 uint64_t n=counts->seen[point];if(n==UINT64_MAX)return 0;
 ++n;counts->seen[point]=n;*sequence=n;
 return n<=512 || !(n&(n-1));
}
/* Controller-local windows prevent a busy unrelated actor from exhausting
 * the first samples for the prisoner under investigation. Fixed TLS capacity;
 * full-width identities, no eviction/reuse inference and no guest mutation. */
enum { SE_CARTPOSE_PHYSICS_CONTROLLERS64=128 };
typedef struct { uint64_t controller,seen[2]; } SeCartPosePhysicsEntry64;
typedef struct { SeCartPosePhysicsEntry64 entries[SE_CARTPOSE_PHYSICS_CONTROLLERS64]; unsigned used; } SeCartPosePhysicsCounts64;
static inline int se_cartpose_physics_sample64(SeCartPosePhysicsCounts64 *counts,
                                              unsigned operation,uint64_t controller,
                                              uint64_t *sequence) {
 if(!counts||!sequence||!controller||operation>=2)return 0;
 unsigned i;
 for(i=0;i<counts->used;++i)if(counts->entries[i].controller==controller)break;
 if(i==counts->used) {
  if(i==SE_CARTPOSE_PHYSICS_CONTROLLERS64)return 0;
  counts->entries[i].controller=controller;counts->used++;
 }
 uint64_t n=counts->entries[i].seen[operation];
 if(n==UINT64_MAX)return 0;
 ++n;counts->entries[i].seen[operation]=n;*sequence=n;
 return n<=32||!(n&(n-1));
}
/* Each field gets its own clone so an inaccessible field cannot hide later
 * readable ones. A bad read is evidence only, never a guest SE_MEMORY stop. */
static inline uint64_t se_cartpose_peek64(const SeCpu *cpu,uint64_t base,
                                         uint64_t offset,unsigned bytes,int *ok) {
 *ok=0;
 if(!cpu||!base||!bytes||bytes>8||base>UINT64_MAX-offset||
    base+offset>UINT64_MAX-(bytes-1))return 0;
 SeCpu peek=*cpu;peek.error=0;
 uint64_t value=se_load(&peek,base+offset,bytes);
 if(peek.error)return 0;
 *ok=1;return value;
}
/* Retain only a guest address observed at a genuine quest API boundary.
 * This is diagnostic host state; never look up/invoke a quest or change it.
 * Stage is the original maximum-stage field, not fragment completion. */
static uint64_t se_cartpose_mq101_address64;
/* Additional opt-in, gated by an actually observed quest API address. Do not
 * consume the bounded sample window during startup/cart motion. Stage is only
 * an observation gate, never a quest completion or package success verdict. */
static inline int se_cartpose_physics_ready64(const SeCpu *cpu,const char *value) {
 if(!se_cartpose_mode64(value))return 0;
 uint64_t quest=__atomic_load_n(&se_cartpose_mq101_address64,__ATOMIC_RELAXED);
 int ok;uint64_t form=se_cartpose_peek64(cpu,quest,0x14,4,&ok);
 if(!ok||form!=UINT64_C(0x3372b))return 0;
 uint64_t stage=se_cartpose_peek64(cpu,quest,0x228,2,&ok);
 return ok&&stage>=70;
}
static inline void se_cartpose_note_quest64(const SeCpu *cpu,uint64_t quest) {
 int ok;uint64_t form=se_cartpose_peek64(cpu,quest,0x14,4,&ok);
 if(ok&&form==UINT64_C(0x3372b))
  __atomic_store_n(&se_cartpose_mq101_address64,quest,__ATOMIC_RELAXED);
}
/* Path observations are raw bytes with declared bounds, not decoded layouts.
 * No float formatting: reads cannot modify native floating-point state. */
static inline void se_cartpose_blob64(FILE *out,const SeCpu *cpu,const char *name,
                                      uint64_t base,unsigned bytes) {
 fprintf(out," %s=",name);
 SeCpu copy=*cpu;copy.error=0;
 for(unsigned offset=0;offset<bytes;++offset) {
  if(!base||base>UINT64_MAX-offset){fputs("/unreadable",out);break;}
  uint64_t value=se_load(&copy,base+offset,1);
  if(copy.error){fputs("/unreadable",out);break;}
  fprintf(out,"%02x",(unsigned)value);
 }
}
/* Supplied static-patrol lists are distinct from navmesh builder inputs.
 * Their original location stride is48B, bounded to64 records. */
static inline void se_cartpose_supplied_list64(FILE *out,const SeCpu *cpu,uint64_t list) {
 int ok;uint64_t count=se_cartpose_peek64(cpu,list,0x18,4,&ok);
 if(!ok)return;
 fprintf(out," supplied_location_count=%llu",(unsigned long long)count);
 if(count&&count<=64){uint64_t points=se_cartpose_peek64(cpu,list,8,8,&ok);
  if(ok)se_cartpose_blob64(out,cpu,"supplied_locations_private",points,(unsigned)count*48);}
}
static inline void se_cartpose_supplied_handles64(FILE *out,const SeCpu *cpu,uint64_t list) {
 int ok;uint64_t count=se_cartpose_peek64(cpu,list,0x10,4,&ok);
 if(!ok)return;
 fprintf(out," supplied_reference_count=%llu",(unsigned long long)count);
 if(count&&count<=64){uint64_t points=se_cartpose_peek64(cpu,list,0,8,&ok);
  if(ok)se_cartpose_blob64(out,cpu,"supplied_reference_handles_private",points,(unsigned)count*4);}
}
static inline void se_cartpose_path64(FILE *out,const SeCpu *cpu,const SeCartPoseFrame64 *frame) {
 for(unsigned i=0;i<4;++i) {
  char name[32];snprintf(name,sizeof name,"path_arg%u_private",i);
  se_cartpose_blob64(out,cpu,name,frame->args[i],256);
 }
 se_cartpose_blob64(out,cpu,"path_stack_private",frame->rsp,128);
 uint64_t target=se_cartpose_points64[frame->point].target;
 if(target==UINT64_C(0x1411a3740))se_cartpose_supplied_list64(out,cpu,frame->args[1]);
 if(target==UINT64_C(0x1404751f0)){
  int ok;uint64_t list=se_cartpose_peek64(cpu,frame->args[1],0,8,&ok);
  if(ok)se_cartpose_supplied_list64(out,cpu,list);
  se_cartpose_supplied_handles64(out,cpu,frame->args[0]);
 }
 if(target==UINT64_C(0x1404723e0)||target==UINT64_C(0x140474460)){
  int ok;uint64_t context=se_cartpose_peek64(cpu,frame->args[1],0,8,&ok);
  if(ok){uint64_t actor=se_cartpose_peek64(cpu,context,0,8,&ok);
   if(ok)se_cartpose_blob64(out,cpu,"supplied_actor_private",actor,0x80);}
  uint64_t state=se_cartpose_peek64(cpu,frame->args[1],8,8,&ok);
  if(ok){se_cartpose_blob64(out,cpu,"supplied_patrol_state_private",state,0x60);
   uint64_t data=se_cartpose_peek64(cpu,state,0x10,8,&ok);
   if(ok){se_cartpose_blob64(out,cpu,"supplied_patrol_data_private",data,0x40);
    if(data<=UINT64_MAX-0x18)se_cartpose_supplied_handles64(out,cpu,data+0x18);}}
 }
 if(target==UINT64_C(0x1411a3a10)){
  int ok;uint64_t request=se_cartpose_peek64(cpu,frame->args[2],0,8,&ok);
  if(ok&&request)se_cartpose_blob64(out,cpu,"reconstructed_request_private",request,256);
 }

 if(target==UINT64_C(0x1411e99a0)||target==UINT64_C(0x1411ea610)||target==UINT64_C(0x1411ea8f0)||target==UINT64_C(0x1411eb030)||target==UINT64_C(0x1411eba60)||target==UINT64_C(0x1411ec740)||target==UINT64_C(0x1411eab90)||target==UINT64_C(0x1411e9d30)||target==UINT64_C(0x1411ea7b0)) {
  int ok;uint64_t request=se_cartpose_peek64(cpu,frame->args[0],8,8,&ok);
  if(ok)se_cartpose_blob64(out,cpu,"builder_request_private",request,256);
  uint64_t route=se_cartpose_peek64(cpu,frame->args[0],16,8,&ok);
  if(ok&&route) {
   se_cartpose_blob64(out,cpu,"builder_route_private",route,176);
   uint64_t fine_n=se_cartpose_peek64(cpu,route,0xa0,4,&ok);
   if(ok&&fine_n&&fine_n<=64){uint64_t fine=se_cartpose_peek64(cpu,route,0x90,8,&ok);if(ok)se_cartpose_blob64(out,cpu,"builder_fine_private",fine,(unsigned)fine_n*72);}
   uint64_t n=se_cartpose_peek64(cpu,route,0x80,4,&ok);
   if(ok&&n&&n<=64) {
    uint64_t cap=se_cartpose_peek64(cpu,route,8,4,&ok);
    if(ok) {
     uint64_t points=route+16;
     if(!(cap&UINT64_C(0x80000000)))points=se_cartpose_peek64(cpu,route,16,8,&ok);
     if(ok)se_cartpose_blob64(out,cpu,"builder_corridor_private",points,(unsigned)n*56);
    }
   }
  }
 }

 if(target==UINT64_C(0x1411b9be0)||target==UINT64_C(0x1411b8f00)||target==UINT64_C(0x14077f6f0)||target==UINT64_C(0x1411a3a10)) {
  int ok;uint64_t path=se_cartpose_peek64(cpu,frame->args[1],0,8,&ok);
  if(ok&&path) {
   se_cartpose_blob64(out,cpu,"path_object_private",path,176);
   uint64_t n=se_cartpose_peek64(cpu,path,0xa0,4,&ok);
   if(ok&&n&&n<=64) {
    uint64_t points=se_cartpose_peek64(cpu,path,0x90,8,&ok);
    if(ok)se_cartpose_blob64(out,cpu,"path_points_private",points,(unsigned)n*72);
   }
  }
 }
}
static inline void se_cartpose_field64(FILE *out,const SeCpu *cpu,const char *name,
                                       uint64_t base,uint64_t offset,unsigned bytes) {
 int ok;uint64_t value=se_cartpose_peek64(cpu,base,offset,bytes,&ok);
 fprintf(out," %s=",name);
 if(ok)fprintf(out,"0x%llx",(unsigned long long)value);else fputs("unreadable",out);
}
static inline void se_cartpose_quest64(FILE *out,const SeCpu *cpu,uint64_t quest) {
 fprintf(out," quest=0x%llx",(unsigned long long)quest);
 se_cartpose_field64(out,cpu,"quest_form",quest,0x14,4);
 se_cartpose_field64(out,cpu,"quest_max_stage_228",quest,0x228,2);
 se_cartpose_field64(out,cpu,"quest_flags_dc",quest,0xdc,1);
}
static inline void se_cartpose_actor64(FILE *out,const SeCpu *cpu,uint64_t actor) {
 fprintf(out," actor=0x%llx",(unsigned long long)actor);
 se_cartpose_field64(out,cpu,"actor_vt",actor,0,8);
 se_cartpose_field64(out,cpu,"actor_form",actor,0x14,4);
 se_cartpose_field64(out,cpu,"actor_type",actor,0x1a,1);
 se_cartpose_field64(out,cpu,"actor_c8",actor,0xc8,4);
 se_cartpose_field64(out,cpu,"actor_e8",actor,0xe8,4);
 se_cartpose_field64(out,cpu,"actor_process_f8",actor,0xf8,8);
 se_cartpose_field64(out,cpu,"actor_vehicle_1f0",actor,0x1f0,4);
 /* Read-only layout candidates, separately tagged until original code and
  * captured TESForm metadata establish their runtime interpretation. Offsets
  * agree with CommonLibSSE-NG AIProcess/ActorPackage/MiddleHighProcessData.
  * No lookup, callback, handle resolution or guest write is performed. */
 int process_ok,middle_ok,package_ok,once_ok;
 uint64_t process=se_cartpose_peek64(cpu,actor,0xf8,8,&process_ok);
 if(!process_ok)process=0;
 se_cartpose_field64(out,cpu,"process_middle_candidate_8",process,8,8);
 se_cartpose_field64(out,cpu,"process_high_candidate_10",process,0x10,8);
 se_cartpose_field64(out,cpu,"process_package_candidate_20",process,0x20,8);
 se_cartpose_field64(out,cpu,"process_package_target_candidate_30",process,0x30,4);
 se_cartpose_field64(out,cpu,"process_procedure_candidate_34",process,0x34,4);
 se_cartpose_field64(out,cpu,"process_level_candidate_137",process,0x137,1);
 uint64_t middle=se_cartpose_peek64(cpu,process,8,8,&middle_ok);
 uint64_t package=se_cartpose_peek64(cpu,process,0x20,8,&package_ok);
 if(!middle_ok)middle=0;
 if(!package_ok)package=0;
 se_cartpose_field64(out,cpu,"package_candidate_form",package,0x14,4);
 se_cartpose_field64(out,cpu,"package_candidate_type",package,0x1a,1);
 se_cartpose_field64(out,cpu,"middle_once_package_candidate_60",middle,0x60,8);
 se_cartpose_field64(out,cpu,"middle_graph_manager_candidate_1a8",middle,0x1a8,8);
 se_cartpose_field64(out,cpu,"middle_furniture_handle_candidate_208",middle,0x208,4);
 se_cartpose_field64(out,cpu,"middle_furniture_idle_candidate_228",middle,0x228,8);
 se_cartpose_field64(out,cpu,"middle_furniture_subgraph_candidate_294",middle,0x294,4);
 se_cartpose_field64(out,cpu,"middle_furniture_marker_candidate_2e8",middle,0x2e8,4);
 uint64_t once=se_cartpose_peek64(cpu,middle,0x60,8,&once_ok);
 if(!once_ok)once=0;
 se_cartpose_field64(out,cpu,"once_package_candidate_form",once,0x14,4);
 se_cartpose_field64(out,cpu,"once_package_candidate_type",once,0x1a,1);
}
static inline void se_cartpose_graph64(FILE *out,const SeCpu *cpu,uint64_t graph) {
 fprintf(out," graph=0x%llx",(unsigned long long)graph);
 se_cartpose_field64(out,cpu,"graph_vt",graph,0,8);
 se_cartpose_field64(out,cpu,"graph_handle_f0",graph,0xf0,8);
 se_cartpose_field64(out,cpu,"graph_110",graph,0x110,8);
 se_cartpose_field64(out,cpu,"graph_220",graph,0x220,8);
 se_cartpose_field64(out,cpu,"graph_238",graph,0x238,8);
 int ok;uint64_t handle=se_cartpose_peek64(cpu,graph,0xf0,8,&ok);
 if(ok)se_cartpose_field64(out,cpu,"handle_payload_88",handle,0x88,8);
 se_cartpose_field64(out,cpu,"graph_behavior_candidate_208",graph,0x208,8);
 se_cartpose_field64(out,cpu,"graph_holder_candidate_210",graph,0x210,8);
 se_cartpose_field64(out,cpu,"graph_root_candidate_218",graph,0x218,8);
 se_cartpose_field64(out,cpu,"graph_bone_count_candidate_240",graph,0x240,2);
 uint64_t holder=se_cartpose_peek64(cpu,graph,0x210,8,&ok);
 if(ok) {
  se_cartpose_field64(out,cpu,"graph_holder_candidate_form",holder,0x14,4);
  se_cartpose_field64(out,cpu,"graph_holder_candidate_type",holder,0x1a,1);
 }
}
/* Captured original operands remain private. Every access uses a CPU clone;
 * raw names are observations and do not assert object type or animation state.
 * Native Map/Unmap records identify call ancestry, not the palette producer. */
typedef struct {uint64_t resource,data;uint32_t row,depth;} SeCartPoseMap64;
static _Thread_local SeCartPoseMap64 se_cartpose_maps64[128];
/* Original update3f0f90 dereferences tether+28 -> parent+30 ->
 * collision+40 -> wrapper+20, then uses real getter slots198/1a0.
 * Every link is optional evidence; these bytes do not assert RTTI or a
 * correct live attachment. Constructor entries retain raw args separately. */
static inline void se_cartpose_tether64(FILE *out,const SeCpu *cpu,
                                       uint64_t tether) {
 int ok;se_cartpose_blob64(out,cpu,"tether_private",tether,0x38);
 uint64_t target=se_cartpose_peek64(cpu,tether,0x10,8,&ok);
 if(ok){fprintf(out," tether_target=0x%llx",(unsigned long long)target);
  se_cartpose_blob64(out,cpu,"tether_target_node_private",target,0xb0);}
 uint64_t node=se_cartpose_peek64(cpu,tether,0x28,8,&ok);
 if(!ok)return;
 fprintf(out," tether_source=0x%llx",(unsigned long long)node);
 se_cartpose_blob64(out,cpu,"tether_source_node_private",node,0xb0);
 uint64_t parent=se_cartpose_peek64(cpu,node,0x30,8,&ok);if(!ok)return;
 uint64_t collision=se_cartpose_peek64(cpu,parent,0x40,8,&ok);if(!ok)return;
 uint64_t wrapper=se_cartpose_peek64(cpu,collision,0x20,8,&ok);if(!ok)return;
 fprintf(out," tether_wrapper=0x%llx",(unsigned long long)wrapper);
 se_cartpose_blob64(out,cpu,"tether_wrapper_private",wrapper,0x28);
 uint64_t body=se_cartpose_peek64(cpu,wrapper,0x10,8,&ok);if(!ok)return;
 fprintf(out," tether_body=0x%llx",(unsigned long long)body);
 /* Full bounded prefix includes the observed getter operands1a0/1e0.
  * Getter bytecode, not a guessed motion layout, grounds those offsets. */
 se_cartpose_blob64(out,cpu,"tether_body_private",body,0x250);
}
static inline void se_cartpose_pose64(FILE *out,const SeCpu *cpu,
                                      const SeCartPoseFrame64 *frame,int after) {
 for(unsigned i=0;i<16;++i)fprintf(out," pose_r%u=0x%llx",i,(unsigned long long)cpu->r[i]);
 for(unsigned i=0;i<16;++i){fprintf(out," pose_xmm%u=",i);for(unsigned j=0;j<16;++j)fprintf(out,"%02x",cpu->xmm[i][j]);}
 se_cartpose_blob64(out,cpu,"pose_entry_stack",frame->rsp,512);
 if(se_cartpose_points64[frame->point].target==UINT64_C(0x1403f0f90))
  se_cartpose_tether64(out,cpu,frame->args[0]);
 for(unsigned i=0;i<4;++i){char name[32];snprintf(name,sizeof name,"pose_arg%u_bytes",i);se_cartpose_blob64(out,cpu,name,frame->args[i],128);}
 if(se_cartpose_points64[frame->point].target==UINT64_C(0x140d46c20)){
  int ok;uint64_t a=frame->args[0];
  uint64_t transforms=se_cartpose_peek64(cpu,a,0x30,8,&ok);
  if(ok){se_cartpose_blob64(out,cpu,"pose_skin_transform_ptrs",transforms,128);for(unsigned i=0;i<4;++i){uint64_t t=se_cartpose_peek64(cpu,transforms,8*i,8,&ok);if(ok){char name[32];snprintf(name,sizeof name,"pose_skin_transform%u",i);se_cartpose_blob64(out,cpu,name,t,52);}}}
  uint64_t root=se_cartpose_peek64(cpu,a,0x20,8,&ok);if(ok){se_cartpose_blob64(out,cpu,"pose_skin_root",root,256);uint64_t name=se_cartpose_peek64(cpu,root,0x10,8,&ok);if(ok)se_cartpose_blob64(out,cpu,"pose_skin_root_name",name,64);}
 }
 if(se_cartpose_points64[frame->point].target==UINT64_C(0x70050010e0)){
  int ok;uint64_t output=se_cartpose_peek64(cpu,frame->rsp,0x30,8,&ok);
  if(ok){se_cartpose_blob64(out,cpu,"pose_map_output",output,16);
   if(after&&!cpu->error&&!(uint32_t)cpu->r[0]&&frame->return_valid&&frame->rsp<=UINT64_MAX-8&&cpu->r[4]==frame->rsp+8&&cpu->rip==frame->return_pc){
    uint64_t data=se_cartpose_peek64(cpu,output,0,8,&ok);
    if(ok){uint32_t row=(uint32_t)se_cartpose_peek64(cpu,output,8,4,&ok);if(ok){uint32_t depth=(uint32_t)se_cartpose_peek64(cpu,output,12,4,&ok);
     if(ok)for(unsigned i=0;i<128;++i)if(!se_cartpose_maps64[i].resource||se_cartpose_maps64[i].resource==frame->args[1]){se_cartpose_maps64[i]=(SeCartPoseMap64){frame->args[1],data,row,depth};break;}
    }}
   }
  }
 }
 if(!after&&se_cartpose_points64[frame->point].target==UINT64_C(0x70050010f0))
  for(unsigned i=0;i<128;++i)if(se_cartpose_maps64[i].resource==frame->args[1]){
   SeCartPoseMap64 *m=&se_cartpose_maps64[i];fprintf(out," pose_map_data=0x%llx pose_map_row=%u pose_map_depth=%u",(unsigned long long)m->data,m->row,m->depth);
   if(m->row==3840||m->depth==3840)se_cartpose_blob64(out,cpu,"pose_mapped_3840",m->data,3840);
   else se_cartpose_blob64(out,cpu,"pose_mapped_prefix",m->data,128);
   break;
  }
}
static inline void se_cartpose_log64(FILE *out,const SeCpu *cpu,
                                     const SeCartPoseFrame64 *frame,int after,int status) {
 if(!out||!cpu||!frame||frame->point>=SE_CARTPOSE_POINTS64)return;
 int saved_errno=errno;
 const SeCartPosePoint64 *point=&se_cartpose_points64[frame->point];
 int returned=after&&status==SE_OK&&!cpu->error&&frame->return_valid&&
  frame->rsp<=UINT64_MAX-8&&cpu->r[4]==frame->rsp+8&&cpu->rip==frame->return_pc;
 struct timespec now={0};int clock_ok=!clock_gettime(CLOCK_MONOTONIC,&now);
 flockfile(out);
 fprintf(out,"cartpose64 phase=%s target=0x%llx role=%s sample=%llu caller=0x%llx entry_rsp=0x%llx return_pc=0x%llx return_valid=%d pc=0x%llx rsp=0x%llx returned=%d steps=%llu error=%d status=%d rax=0x%llx al=%u mxcsr=0x%x native_mono=%lld:%09ld clock_ok=%d",
  after?"exit":"enter",(unsigned long long)point->target,point->name,
  (unsigned long long)frame->sequence,(unsigned long long)frame->caller,
  (unsigned long long)frame->rsp,(unsigned long long)frame->return_pc,frame->return_valid,
  (unsigned long long)cpu->rip,(unsigned long long)cpu->r[4],returned,(unsigned long long)cpu->steps,cpu->error,status,
  (unsigned long long)cpu->r[0],(unsigned)(cpu->r[0]&255),cpu->mxcsr,
  (long long)now.tv_sec,now.tv_nsec,clock_ok);
 for(unsigned i=0;i<4;++i)fprintf(out," entry_arg%u=0x%llx xmm%u_lo=0x%llx",i,
  (unsigned long long)frame->args[i],i,(unsigned long long)se_lane(cpu->xmm[i],0,8));
 se_cartpose_field64(out,cpu,"teb_tid",cpu->gs_base,0x48,8);
 uint64_t mq101=__atomic_load_n(&se_cartpose_mq101_address64,__ATOMIC_RELAXED);
 int mq_ok;uint64_t mq_form=se_cartpose_peek64(cpu,mq101,0x14,4,&mq_ok);
 if(mq_ok&&mq_form==UINT64_C(0x3372b)) {
  fprintf(out," mq101_observed=0x%llx",(unsigned long long)mq101);
  se_cartpose_field64(out,cpu,"mq101_max_stage_228",mq101,0x228,2);
 }
 if(returned && (point->target==UINT64_C(0x1409ea030)||point->target==UINT64_C(0x14066edf0))) {
  /* Actual original getter result, including its original override selection.
   * Never interpret RAX from a pending/stopped dispatch as a package return. */
  fprintf(out," returned_package=0x%llx",(unsigned long long)cpu->r[0]);
  se_cartpose_field64(out,cpu,"returned_package_form",cpu->r[0],0x14,4);
  se_cartpose_field64(out,cpu,"returned_package_type",cpu->r[0],0x1a,1);
 }
 switch(point->kind) {
 case SE_CP_PATH64:se_cartpose_path64(out,cpu,frame);break;
 case SE_CP_POSE64:se_cartpose_pose64(out,cpu,frame,after);break;
 case SE_CP_VM_ACTOR64:
  se_cartpose_actor64(out,cpu,frame->args[2]);
  se_cartpose_field64(out,cpu,"arg3_vt",frame->args[3],0,8);
  se_cartpose_field64(out,cpu,"arg3_form",frame->args[3],0x14,4);break;
 case SE_CP_ACTOR64:se_cartpose_actor64(out,cpu,frame->args[0]);break;
 case SE_CP_PROCESS64:
  se_cartpose_actor64(out,cpu,frame->args[1]);
  se_cartpose_field64(out,cpu,"process_10",frame->args[0],0x10,8);
  /* Original actor-check passes its idle in R9 to this process checker. */
  se_cartpose_field64(out,cpu,"process_idle_form",frame->args[3],0x14,4);
  se_cartpose_field64(out,cpu,"process_idle_type",frame->args[3],0x1a,1);break;
 case SE_CP_GRAPH64:
  /* The loader builds a graph in its RCX destination. Capture raw offsets,
   * even if the constructor is incomplete; never assert dynamic identity. */
  se_cartpose_graph64(out,cpu,frame->args[0]);break;
 case SE_CP_DB64:
  se_cartpose_field64(out,cpu,"db_vt",frame->args[0],0,8);
  se_cartpose_field64(out,cpu,"db_20",frame->args[0],0x20,8);
  if(point->target==UINT64_C(0x140ba9d60))
   se_cartpose_field64(out,cpu,"db_168",frame->args[0],0x168,4);break;
 case SE_CP_HKLOAD64:
  se_cartpose_field64(out,cpu,"stream_vt",frame->args[0],0,8);
  se_cartpose_field64(out,cpu,"load_error_code",frame->args[1],0,4);
  se_cartpose_field64(out,cpu,"load_error_string_raw",frame->args[1],8,8);break;
 case SE_CP_HKFORMAT64:
  se_cartpose_field64(out,cpu,"stream_vt",frame->args[0],0,8);
  se_cartpose_field64(out,cpu,"format_code",frame->args[1],0,4);
  se_cartpose_field64(out,cpu,"format_4_raw",frame->args[1],4,4);
  se_cartpose_field64(out,cpu,"format_8_raw",frame->args[1],8,8);break;
 case SE_CP_VM_QUEST64:se_cartpose_quest64(out,cpu,frame->args[2]);break;
 case SE_CP_QUEST64:se_cartpose_quest64(out,cpu,frame->args[0]);break;
 case SE_CP_BEHAVIOR64:
  se_cartpose_field64(out,cpu,"behavior_vt",frame->args[0],0,8);
  se_cartpose_field64(out,cpu,"behavior_98",frame->args[0],0x98,8);
  se_cartpose_field64(out,cpu,"context_8",frame->args[1],8,8);break;
 case SE_CP_PHYSICS64: {
  /* Original ed6120 reads wrapper+350/body+20/velocity+230; ed6160
   * passes vector RDX and controller step+88 into original b7e7b0.
   * Retain integer bit patterns to leave native FP status untouched. */
  uint64_t cc=frame->args[0];int ok;
  fprintf(out," physics_controller=0x%llx vector_arg=0x%llx",
   (unsigned long long)cc,(unsigned long long)frame->args[1]);
  se_cartpose_field64(out,cpu,"physics_vt",cc,0,8);
  se_cartpose_field64(out,cpu,"physics_step_88",cc,0x88,4);
  for(unsigned i=0;i<4;++i) {
   char name[40];snprintf(name,sizeof name,"velocity_arg_%u",i);
   se_cartpose_field64(out,cpu,name,frame->args[1],4*i,4);
   snprintf(name,sizeof name,"controller_out_90_%u",i);
   se_cartpose_field64(out,cpu,name,cc,0x90+4*i,4);
  }
  uint64_t wrapper=se_cartpose_peek64(cpu,cc,0x350,8,&ok);
  uint64_t body=ok?se_cartpose_peek64(cpu,wrapper,0x20,8,&ok):0;
  fputs(" physics_body=",out);
  if(ok)fprintf(out,"0x%llx",(unsigned long long)body);
  else fputs("unreadable",out);
  if(ok)for(unsigned i=0;i<4;++i) {
   char name[40];snprintf(name,sizeof name,"body_velocity_230_%u",i);
   se_cartpose_field64(out,cpu,name,body,0x230+4*i,4);
  }
  break;
 }
 default:break;
 }
 fputc('\n',out);funlockfile(out);errno=saved_errno;
}
/* Out-of-line slow path; the wrapper retains its existing dispatch call so
 * subsequent EH/stopdump transformations still instrument that same call. */
static __attribute__((noinline)) void se_cartpose_begin64(const SeCpu *cpu,uint64_t target,
                                                          SeCartPoseFrame64 *frame) {
 frame->point=SE_CARTPOSE_POINTS64;
 int point=se_cartpose_point64(target);
 if(point<0)return;
 unsigned kind=se_cartpose_points64[point].kind;
 if(kind==SE_CP_POSE64) {
  int saved_errno=errno,ok;uint64_t quest=__atomic_load_n(&se_cartpose_mq101_address64,__ATOMIC_RELAXED);
  uint64_t form=se_cartpose_peek64(cpu,quest,0x14,4,&ok);
  int ready=se_cartpose_mode64(getenv("SE64_CARTDISMOUNT_DIAG"))&&ok&&form==UINT64_C(0x3372b);
  uint64_t stage=ready?se_cartpose_peek64(cpu,quest,0x228,2,&ok):0;
  errno=saved_errno;if(!ready||!ok||stage<10)return;
 }
 if(kind==SE_CP_PHYSICS64) {
  int saved_errno=errno;
  int ready=se_cartpose_physics_ready64(cpu,getenv("SE64_CARTPOSE_PHYSICS"));
  errno=saved_errno;
  if(!ready)return;
 }
 /* Explicit route mode captures initial path construction during LOAD too.
  * A quest API observation may occur after those requests; requiring it
  * silently loses the very construction under investigation. */
 if(kind==SE_CP_PATH64) {
  int saved_errno=errno;
  int ready=se_cartpose_mode64(getenv("SE64_ROUTE_DIAG"));
  errno=saved_errno;
  if(!ready)return;
 }
 if(kind==SE_CP_VM_QUEST64)se_cartpose_note_quest64(cpu,cpu->r[8]);
 if(kind==SE_CP_QUEST64)se_cartpose_note_quest64(cpu,cpu->r[1]);
 static _Thread_local SeCartPoseCounts64 counts;
 uint64_t sequence;
 if(kind==SE_CP_PHYSICS64) {
  static _Thread_local SeCartPosePhysicsCounts64 physics_counts;
  unsigned operation=target==UINT64_C(0x140ed6160);
  if(!se_cartpose_physics_sample64(&physics_counts,operation,cpu->r[1],&sequence))return;
 } else if(kind==SE_CP_PATH64||kind==SE_CP_POSE64) {
  if(!se_cartpose_route_sample64(&counts,(unsigned)point,&sequence))return;
 } else if(!se_cartpose_sample64(&counts,(unsigned)point,&sequence))return;
 int saved_errno=errno;
 frame->point=(unsigned)point;frame->sequence=sequence;
 frame->args[0]=cpu->r[1];frame->args[1]=cpu->r[2];
 frame->args[2]=cpu->r[8];frame->args[3]=cpu->r[9];
 frame->caller=cpu->rip;frame->rsp=cpu->r[4];int ok;
 frame->return_pc=se_cartpose_peek64(cpu,frame->rsp,0,8,&ok);frame->return_valid=ok;
 se_cartpose_log64(stderr,cpu,frame,0,0);errno=saved_errno;
}
static inline void se_cartpose_end64(const SeCpu *cpu,const SeCartPoseFrame64 *frame,int rc) {
 if(frame->point<SE_CARTPOSE_POINTS64)se_cartpose_log64(stderr,cpu,frame,1,rc);
}
static __attribute__((noinline)) int se_cartpose_call64(SeCpu *cpu,uint64_t target,
                                                       int (*next)(SeCpu*,uint64_t)) {
 SeCartPoseFrame64 frame;
 se_cartpose_begin64(cpu,target,&frame);
 int rc=next(cpu,target);int saved_errno=errno;
 se_cartpose_end64(cpu,&frame,rc);errno=saved_errno;
 return rc;
}
/* Opt-in observation of direct AOT calls through the existing safepoint.
 * The original callback runs once at every original boundary. Guest state,
 * scheduler policy and imported returns are never replaced. Pending host
 * trampolines retain diagnostic frames until a genuine guest RET is seen. */
enum { SE_ROUTE_TRACE_FRAMES64=64 };
typedef struct SeRouteTraceState64 {
 SeCpu *cpu;int (*prior_safepoint)(SeCpu*);
 SeCartPoseFrame64 frames[SE_ROUTE_TRACE_FRAMES64];unsigned used;
} SeRouteTraceState64;
typedef struct {SeCpu *cpu;SeRouteTraceState64 *state,*prior_active;int (*prior_safepoint)(SeCpu*);SePhysicsCaptureScope64 physics;SeFnCaptureScope64 fn;} SeRouteTrace64;
static _Thread_local SeRouteTraceState64 se_route_trace_state64;
static _Thread_local SeRouteTraceState64 *se_route_trace_active64;
static inline int se_route_trace_root64(uint64_t target) {
 return target==UINT64_C(0x1403f0f90)||target==UINT64_C(0x1403f13d0)||target==UINT64_C(0x1403f17a0)||target==UINT64_C(0x140d46c20)||target==UINT64_C(0x1402ff1a0)||target==UINT64_C(0x140d39ef0)||target==UINT64_C(0x1404723e0)||target==UINT64_C(0x140474460)||target==UINT64_C(0x1404751f0)||target==UINT64_C(0x1411a3740)||target==UINT64_C(0x14077f6f0)||target==UINT64_C(0x1411a3a10)||
  target==UINT64_C(0x1411e9520)||target==UINT64_C(0x1404f2300)||
  target==UINT64_C(0x14119eb60)||target==UINT64_C(0x1404d0c90)||
  target==UINT64_C(0x1404fbf20)||target==UINT64_C(0x1411b8f00)||
  target==UINT64_C(0x1411b97b0)||target==UINT64_C(0x1411b9920)||
  target==UINT64_C(0x1411e99a0);
}
/* Explicit comma-separated full64 observed TEB ids select diagnostic CPUs.
 * No default ids, thread allocation, name inference or guest writes. */
static inline int se_route_trace_thread64(const SeCpu *cpu,const char *list) {
 if(!list||!*list||!cpu||cpu->gs_base>UINT64_MAX-0x48)return 0;
 int ok;uint64_t tid=se_cartpose_peek64(cpu,cpu->gs_base,0x48,8,&ok);
 if(!ok)return 0;
 int match=0;unsigned count=0;
 while(*list) {
  if(*list=='-'||*list=='+'||*list==' '||++count>32)return 0;
  char *end=NULL;errno=0;uint64_t n=strtoull(list,&end,0);
  if(errno||end==list||(*end&&*end!=','))return 0;
  if(n==tid)match=1;
  if(!*end)break;
  list=end+1;if(!*list)return 0;
 }
 return match;
}
static inline void se_route_trace_returns64(SeCpu *cpu,SeRouteTraceState64 *s) {
 while(s->used) {
  SeCartPoseFrame64 *f=&s->frames[s->used-1];
  if(!f->return_valid||f->rsp>UINT64_MAX-8||cpu->r[4]!=f->rsp+8||cpu->rip!=f->return_pc)break;
  se_cartpose_end64(cpu,f,SE_OK);--s->used;
 }
}
static inline int se_route_trace_point64(uint64_t pc){switch(pc){
 case UINT64_C(0x1403f0f90):
 case UINT64_C(0x1403f13d0):
 case UINT64_C(0x1403f17a0):
 case UINT64_C(0x1402ff1a0):
 case UINT64_C(0x140d39ef0):
 case UINT64_C(0x140d46c20):
 case UINT64_C(0x1404723e0):
 case UINT64_C(0x140474460):
 case UINT64_C(0x1404751f0):
 case UINT64_C(0x1411a3740):
 case UINT64_C(0x14077f6f0):
 case UINT64_C(0x1411a3a10):
 case UINT64_C(0x1411e99a0):
 case UINT64_C(0x1411ea610):
 case UINT64_C(0x1411ea8f0):
 case UINT64_C(0x14121d150):
 case UINT64_C(0x14121d300):
 case UINT64_C(0x1411b9be0):
 case UINT64_C(0x1404d01f0):
 case UINT64_C(0x1411bf900):
 case UINT64_C(0x1411bfc00):
 case UINT64_C(0x1411b8f00):
 case UINT64_C(0x1411b8a80):
 case UINT64_C(0x1411b1330):
 case UINT64_C(0x1411a3f40):
 case UINT64_C(0x1411f04f0):
 case UINT64_C(0x1412244a0):
 case UINT64_C(0x141224ea0):
 case UINT64_C(0x1411eb030):
 case UINT64_C(0x1411eba60):
 case UINT64_C(0x1411ec740):
 case UINT64_C(0x1411eab90):
 case UINT64_C(0x1411e9d30):
 case UINT64_C(0x1411ea7b0):
 case UINT64_C(0x1411e9520):
 case UINT64_C(0x1404f2300):
 case UINT64_C(0x14119eb60):
 return se_cartpose_point64(pc);
 default:return -1;}}
static int se_route_trace_step64(SeCpu *cpu) {
 int saved_errno=errno;SeRouteTraceState64 *s=se_route_trace_active64;
 if(!s){errno=saved_errno;return SE_OK;}
 if(s->cpu==cpu) {
  se_route_trace_returns64(cpu,s);
  int point=se_route_trace_point64(cpu->rip);
  if(point>=0&&(se_cartpose_points64[point].kind==SE_CP_PATH64||se_cartpose_points64[point].kind==SE_CP_POSE64)&&s->used<SE_ROUTE_TRACE_FRAMES64) {
   SeCartPoseFrame64 *top=s->used?&s->frames[s->used-1]:NULL;
   if(!top||top->rsp!=cpu->r[4]||top->point!=(unsigned)point) {
    SeCartPoseFrame64 frame;se_cartpose_begin64(cpu,cpu->rip,&frame);
    if(frame.point<SE_CARTPOSE_POINTS64)s->frames[s->used++]=frame;
   }
  }
 }
 errno=saved_errno;
 return s->prior_safepoint?s->prior_safepoint(cpu):SE_OK;
}
static inline void se_route_trace_begin64(SeCpu *cpu,uint64_t target,SeRouteTrace64 *scope) {
 scope->cpu=NULL;
 se_physics_capture_begin64(cpu,&scope->physics);
 se_fn_capture_begin64(cpu,target,&scope->fn);
 if(!cpu||se_route_trace_active64)return;
 int saved_errno=errno;int enabled=se_cartpose_mode64(getenv("SE64_ROUTE_TRACE"));
 SeRouteTraceState64 *s=&se_route_trace_state64;
 int selected=enabled&&(se_route_trace_root64(target)||
  se_route_trace_thread64(cpu,getenv("SE64_ROUTE_TRACE_TIDS"))||(s->cpu==cpu&&s->used));
 errno=saved_errno;if(!selected)return;
 if(s->cpu!=cpu)s->used=0;
 scope->cpu=cpu;scope->state=s;scope->prior_active=se_route_trace_active64;scope->prior_safepoint=cpu->safepoint;
 s->cpu=cpu;s->prior_safepoint=cpu->safepoint;se_route_trace_active64=s;cpu->safepoint=se_route_trace_step64;
}
static inline void se_route_trace_end64(SeCpu *cpu,SeRouteTrace64 *scope,int status) {
 if(!scope->cpu){se_fn_capture_end64(cpu,&scope->fn,0);se_physics_capture_end64(cpu,&scope->physics);return;}
 int saved_errno=errno;SeRouteTraceState64 *s=scope->state;
 if(!status&&!cpu->error)se_route_trace_returns64(cpu,s);
 if(status!=SE_TAIL_PENDING)while(s->used)se_cartpose_end64(cpu,&s->frames[--s->used],status);
 if(cpu->safepoint==se_route_trace_step64)cpu->safepoint=scope->prior_safepoint;
 se_route_trace_active64=scope->prior_active;errno=saved_errno;
 se_fn_capture_end64(cpu,&scope->fn,status);
 se_physics_capture_end64(cpu,&scope->physics);
}
static inline int se_route_trace_covers64(const SeCpu *cpu,uint64_t target) {
 int point=se_cartpose_point64(target);
 return se_route_trace_active64&&se_route_trace_active64->cpu==cpu&&point>=0&&(se_cartpose_points64[point].kind==SE_CP_PATH64||se_cartpose_points64[point].kind==SE_CP_POSE64);
}
#endif
