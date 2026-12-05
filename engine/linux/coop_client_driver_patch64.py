#!/usr/bin/env python3
"""Fail-closed patcher wiring coop/coop_client_loop64.h into the SE64 NT driver.

Opt-in at runtime:
  - When `./se64.coop`, `SE64_COOP_CONFIG`, and `SE64_COOP_IPC_SOCKET` are absent:
    `se64_coop_client_init64` sets `enabled = 0` (0 syscalls on Present, 0 overhead,
    exact strict cold-prefix SHA preserved).
  - When enabled:
      1. `se64_coop_client_driver_init64()` runs once at startup.
      2. `se64_coop_client_driver_on_present64(c, now_ns)` runs on every post-prefix
         Present (both standard and turn-free bridge_tf Present).
         Verifies all 52 SHA-256 PE code pins fail-closed on first Present, streams
         local player U0 PlayerState at adaptive 5/20/30 Hz, interpolates remote
         players & mirrored NPCs, and updates the read-only Se64CoopHudState snapshot.
      3. `se64_coop_client_driver_destroy64()` sends Leave and closes the IPC socket
         cleanly on exit.

Works on both base and `whloop_driver_patch64.py`-patched `child-locale-driver-nt.c`.

Usage:
  python3 linux/coop_client_driver_patch64.py <in.c> <out.c>
"""
import sys

INC_ANCHOR = '#include "nt_turnfree_block64.h" /* tf context + block protocol (par3 steps 2-3) */\n'

COOP_CLIENT_BLOCK = r'''/* Co-op Phase C1a Client Present-tick loop + HUD snapshot (opt-in; default OFF = 0 overhead). */
#ifdef __ANDROID__
#include <android/log.h>
#define SE64_COOP_ALOG(fmt, ...) __android_log_print(ANDROID_LOG_INFO, "se64-coop", fmt, ##__VA_ARGS__)
#else
#define SE64_COOP_ALOG(fmt, ...) ((void)0)
#endif
#include "coop/coop_client_loop64.h"
static Se64CoopClientLoop64 se64_coop_client_loop64;
static int se64_coop_client_inited64;
static int se64_coop_client_pins_logged64;
static int se64_coop_client_welcome_logged64;
static int se64_coop_active_esp_logged64;
static int se64_coop_bg3_pins_logged64;
static int se64_coop_bg3_auto_voted64;
static uint64_t se64_coop_client_last_log_ns64;
static uint64_t se64_coop_active_logged_spawns64;
static uint64_t se64_coop_active_logged_despawns64;
static uint64_t se64_coop_active_logged_npc_ai64;
static uint64_t se64_coop_active_logged_npc_rest64;
static uint64_t se64_coop_active_logged_pmoves64;
static uint64_t se64_coop_active_logged_nmoves64;
static uint64_t se64_coop_bg3_logged_shows64;
static uint64_t se64_coop_bg3_logged_says64;
static uint64_t se64_coop_bg3_logged_hides64;
static uint64_t se64_coop_revive_logged_arms64;
static uint64_t se64_coop_revive_logged_restores64;
static int      se64_coop_pvis_pins_logged64;
static uint64_t se64_coop_pvis_logged_app64;
static uint64_t se64_coop_pvis_logged_eq64;

static void se64_coop_client_driver_init64(void){
 if(se64_coop_client_inited64)return;
 se64_coop_client_inited64=1;
 int rc=se64_coop_client_init64(&se64_coop_client_loop64,SE64_COOP_DEFAULT_CONFIG_FILE);
 if(rc!=SE64_COOP_CLOOP_OK){
  fprintf(stderr,"[se64-coop-client] config_error rc=%d disabled=1\n",rc);
  fflush(stderr);
  return;
 }
 if(se64_coop_client_loop64.enabled){
  fprintf(stderr,"[se64-coop-client] armed socket=%s world=%s name=%s guest_hz=%u hud=%u active_actors=%u hud_shm=%s cmd_shm=%s\n",
   se64_coop_client_loop64.cfg.socket_path,
   se64_coop_client_loop64.cfg.world_name,
   se64_coop_client_loop64.cfg.display_name,
   (unsigned)se64_coop_client_loop64.cfg.guest_hz,
   (unsigned)se64_coop_client_loop64.cfg.hud_enabled,
   (unsigned)se64_coop_client_loop64.cfg.active_actors,
   se64_coop_client_loop64.hud_shm?se64_coop_client_loop64.hud_shm_path:"(none)",
   se64_coop_client_loop64.cmd_shm?se64_coop_client_loop64.cmd_shm_path:"(none)");
  fflush(stderr);
 }
}

static void se64_coop_client_driver_destroy64(SeCpu*c_or_null){
 if(se64_coop_client_inited64&&se64_coop_client_loop64.enabled){
  if(c_or_null)se64_coop_client_shutdown_active64(&se64_coop_client_loop64,c_or_null);
  const Se64CoopHudState*h=se64_coop_client_hud64(&se64_coop_client_loop64);
  const Se64CoopActiveStats64*as=&se64_coop_client_loop64.active.stats;
  const Se64CoopBg3ClientState64*bg=&se64_coop_client_loop64.bg3;
  const Se64CoopReviveStats64*rs=&se64_coop_client_loop64.revive.stats;
  fprintf(stderr,
   "[se64-coop-client] shutdown present=%llu pins=%u bg3_pins=%u connected=%u welcomed=%u "
   "state_tx=%llu state_rx=%llu npc_batches=%llu online=%u chat=%u grants=%u "
   "leash=%u frozen=%u interp=%llu extrap=%llu snap=%llu rej=%llu "
   "active=%u esp=%u slot=0x%03x spawned=%llu despawned=%llu p_pos=%llu p_rot=%llu "
   "npc_off=%llu npc_on=%llu n_pos=%llu n_rot=%llu q_app=%llu act_err=%llu "
   "bg3_show=%llu bg3_say=%llu bg3_say_ok=%llu bg3_hide=%llu bg3_err=%llu "
   "rev_arm=%llu rev_rest=%llu rev_down=%llu shm_pub=%llu shm_cmd=%llu\n",
   (unsigned long long)se64_coop_client_loop64.present_calls,
   (unsigned)h->pins_verified,
   (unsigned)h->bg3_pins_verified,
   (unsigned)h->connected,
   (unsigned)h->welcomed,
   (unsigned long long)h->state_tx,
   (unsigned long long)h->state_rx,
   (unsigned long long)h->npc_batches_rx,
   (unsigned)h->online_count,
   (unsigned)h->chat_count,
   (unsigned)h->pending_item_grants,
   (unsigned)h->leash_active,
   (unsigned)h->frozen_view,
   (unsigned long long)h->interp_interpolated,
   (unsigned long long)h->interp_extrapolated,
   (unsigned long long)h->interp_snapped,
   (unsigned long long)h->interp_rejected,
   (unsigned)h->active_actors_enabled,
   (unsigned)h->esp_found,
   (unsigned)h->esp_esl_slot,
   (unsigned long long)as->puppets_spawned,
   (unsigned long long)as->puppets_despawned,
   (unsigned long long)as->puppet_pos_calls,
   (unsigned long long)as->puppet_rot_calls,
   (unsigned long long)as->npcs_ai_disabled,
   (unsigned long long)as->npcs_ai_restored,
   (unsigned long long)as->npc_pos_calls,
   (unsigned long long)as->npc_rot_calls,
   (unsigned long long)as->quest_stages_applied,
   (unsigned long long)as->call_errors,
   (unsigned long long)bg->sub_show_calls,
   (unsigned long long)bg->say_calls,
   (unsigned long long)bg->say_ok_calls,
   (unsigned long long)bg->sub_hide_calls,
   (unsigned long long)bg->play_errors,
   (unsigned long long)rs->essential_arms,
   (unsigned long long)rs->essential_restores,
   (unsigned long long)rs->downed_events,
   (unsigned long long)h->shm_hud_writes,
   (unsigned long long)h->shm_cmds_processed);
  fflush(stderr);
 }
 if(se64_coop_client_inited64)se64_coop_client_destroy64(&se64_coop_client_loop64);
}

static void se64_coop_client_driver_on_present64(SeCpu*c,uint64_t now_ns){
 if(__builtin_expect(!se64_coop_client_loop64.enabled,1))return;
 SeExecutionTurn*cc_t=(SeExecutionTurn*)c->execution_context;
 if(cc_t&&!cc_t->held&&se64_bridge_burst64){
  if(se64_bridge_tf_burst_retake64(c))return;
 }
 int use_live=(se64_coop_client_loop64.active.enabled&&cc_t&&cc_t->held&&c->dispatch!=NULL&&c->error==SE_OK);
 SeCpu peek;
 SeCpu*call_cpu=c;
 if(use_live){
  if(cc_t->space){
   c->regions=cc_t->space->regions;
   size_t nreg=__atomic_load_n(&cc_t->space->count,__ATOMIC_ACQUIRE);
   if(nreg>c->region_count)c->region_count=nreg;
  }
 }else{
  peek=*c;
  peek.error=0;
  peek.dispatch=NULL;
  if(cc_t&&cc_t->space){
   peek.regions=cc_t->space->regions;
   size_t nreg=__atomic_load_n(&cc_t->space->count,__ATOMIC_ACQUIRE);
   if(nreg>peek.region_count)peek.region_count=nreg;
  }
  call_cpu=&peek;
 }
 int crc=se64_coop_client_on_present64(&se64_coop_client_loop64,call_cpu,now_ns);
 if(!se64_coop_client_pins_logged64&&se64_coop_client_loop64.pins_checked){
  se64_coop_client_pins_logged64=1;
  fprintf(stderr,"[se64-coop-client] pins_verified ok=%u count=%zu failed_idx=%zu rc=%d\n",
   (unsigned)se64_coop_client_loop64.pins_ok,
   (size_t)SE64_WH_CODE_PIN_COUNT,
   se64_coop_client_loop64.pin_failed_index,crc);
  fflush(stderr);
 }
 if(!se64_coop_active_esp_logged64&&se64_coop_client_loop64.active.esp.checked){
  se64_coop_active_esp_logged64=1;
  const Se64CoopEspDiscovery64*ed=&se64_coop_client_loop64.active.esp;
  fprintf(stderr,"[se64-coop-active] esp_discovery found=%u esl_slot=0x%03x base=0x%08x puppet_bases=%u/20 slot_bases=%u/4 hooks80_ok=%u\n",
   (unsigned)ed->found,(unsigned)ed->esl_slot,ed->runtime_base,
   (unsigned)ed->puppet_bases_resolved,(unsigned)ed->slot_puppet_bases_resolved,
   (unsigned)se64_coop_client_loop64.active.pins_ok);
  fflush(stderr);
 }
 if(!se64_coop_pvis_pins_logged64&&se64_coop_client_loop64.active.pvis_pins_checked){
  se64_coop_pvis_pins_logged64=1;
  fprintf(stderr,"[se64-coop-pvis] pins_verified ok=%u count=%zu failed_idx=%zu\n",
   (unsigned)se64_coop_client_loop64.active.pvis_pins_ok,
   (size_t)SE64_COOP_PVIS_PIN_COUNT,
   se64_coop_client_loop64.active.pvis_pin_failed_index);
  fflush(stderr);
 }
 if(se64_coop_client_loop64.active.pvis_stats.appearance_applies!=se64_coop_pvis_logged_app64||
    se64_coop_client_loop64.active.pvis_stats.equip_calls!=se64_coop_pvis_logged_eq64){
  se64_coop_pvis_logged_app64=se64_coop_client_loop64.active.pvis_stats.appearance_applies;
  se64_coop_pvis_logged_eq64=se64_coop_client_loop64.active.pvis_stats.equip_calls;
  fprintf(stderr,"[se64-coop-pvis] applied app=%llu ninode=%llu eq=%llu uneq=%llu adds=%llu errs=%llu\n",
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.appearance_applies,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.ninode_updates,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.equip_calls,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.unequip_calls,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.item_adds,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.call_errors);
  fflush(stderr);
  SE64_COOP_ALOG("pvis app=%llu nino=%llu eq=%llu uneq=%llu adds=%llu errs=%llu loc_eq_arm=%u loc_app_hp=%u",
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.appearance_applies,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.ninode_updates,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.equip_calls,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.unequip_calls,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.item_adds,
   (unsigned long long)se64_coop_client_loop64.active.pvis_stats.call_errors,
   (unsigned)se64_coop_client_loop64.local_eq.armor_count,
   (unsigned)se64_coop_client_loop64.local_app.num_head_parts);
  for(uint16_t si=0u;si<SE64_COOP_MAX_REMOTE_PLAYERS;++si){
   const Se64CoopActivePuppet64*pp=&se64_coop_client_loop64.active.puppets[si];
   if(!pp->active&&!se64_coop_client_loop64.active.slot_has_app[si]&&!se64_coop_client_loop64.active.slot_has_eq[si])continue;
   const Se64CoopEquipmentSnapshot64*teq=&se64_coop_client_loop64.active.slot_target_eq[si];
   const Se64CoopAppearanceSnapshot64*tapp=&se64_coop_client_loop64.active.slot_target_app[si];
   SE64_COOP_ALOG("slot[%u] act=%u pre=%u race=0x%x fem=%u hp=%u[%x,%x,%x,%x] arm=%u[%x,%x,%x,%x] rh=0x%x lh=0x%x delay_ms=%llu",
    (unsigned)si,(unsigned)pp->active,(unsigned)pp->pre_spawn_app_applied,
    tapp->race_form_id,(unsigned)tapp->is_female,(unsigned)tapp->num_head_parts,
    tapp->num_head_parts>0u?tapp->head_part_fids[0]:0u,
    tapp->num_head_parts>1u?tapp->head_part_fids[1]:0u,
    tapp->num_head_parts>2u?tapp->head_part_fids[2]:0u,
    tapp->num_head_parts>3u?tapp->head_part_fids[3]:0u,
    (unsigned)teq->armor_count,
    teq->armor_count>0u?teq->armor_form_ids[0]:0u,
    teq->armor_count>1u?teq->armor_form_ids[1]:0u,
    teq->armor_count>2u?teq->armor_form_ids[2]:0u,
    teq->armor_count>3u?teq->armor_form_ids[3]:0u,
    teq->right_form_id,teq->left_form_id,
    (unsigned long long)(se64_coop_client_loop64.interp.players[si].clock_target_delay_us/1000u));
  }
 }
 if(!se64_coop_bg3_pins_logged64&&se64_coop_client_loop64.bg3.pins_checked){
  se64_coop_bg3_pins_logged64=1;
  fprintf(stderr,"[se64-coop-bg3] pins_verified ok=%u count=%zu failed_idx=%zu\n",
   (unsigned)se64_coop_client_loop64.bg3.pins_ok,
   (size_t)SE64_COOP_DLG_PIN_COUNT,
   se64_coop_client_loop64.bg3.pin_failed_index);
  fflush(stderr);
 }
 {
  const Se64CoopBg3ClientState64*bg=&se64_coop_client_loop64.bg3;
  const Se64CoopBg3DialogueHud*bh=&se64_coop_client_loop64.hud.bg3_hud;
  if(bg->sub_show_calls!=se64_coop_bg3_logged_shows64){
   se64_coop_bg3_logged_shows64=bg->sub_show_calls;
   fprintf(stderr,"[se64-coop-bg3] ShowSubtitle calls=%llu sub_cnt=%u npc=0x%08x text=\"%s\"\n",
    (unsigned long long)bg->sub_show_calls,bg->last_sub_count,
    bh->speaker_form_id,bh->current_subtitle);
   fflush(stderr);
  }
  if(bg->say_calls!=se64_coop_bg3_logged_says64){
   se64_coop_bg3_logged_says64=bg->say_calls;
   fprintf(stderr,"[se64-coop-bg3] AIProcess::Say calls=%llu ok=%llu say_ret=%u npc=0x%08x topic=0x%08x info=0x%08x\n",
    (unsigned long long)bg->say_calls,(unsigned long long)bg->say_ok_calls,
    (unsigned)bg->last_say_ret,bh->speaker_form_id,bh->active_topic_form_id,bh->active_info_form_id);
   fflush(stderr);
  }
  if(bg->sub_hide_calls!=se64_coop_bg3_logged_hides64){
   se64_coop_bg3_logged_hides64=bg->sub_hide_calls;
   fprintf(stderr,"[se64-coop-bg3] HideSubtitle calls=%llu sub_cnt=%u\n",
    (unsigned long long)bg->sub_hide_calls,bg->last_sub_count);
   fflush(stderr);
  }
  if(!se64_coop_bg3_auto_voted64&&bh->active&&bh->can_vote&&bh->choice_count>0u){
   const char*av=getenv("SE64_COOP_BG3_AUTO_VOTE_IDX");
   if(av&&av[0]>='0'&&av[0]<='9'&&av[1]=='\0'){
    uint32_t idx=(uint32_t)(av[0]-'0');
    if(idx<bh->choice_count){
     int vrc=se64_coop_client_send_bg3_vote(&se64_coop_client_loop64,idx);
     se64_coop_bg3_auto_voted64=1;
     fprintf(stderr,"[se64-coop-bg3] vote_sent idx=%u topic=0x%08x info=0x%08x rc=%d choices=%u\n",
      idx,bh->choices[idx].topic_form_id,bh->choices[idx].info_form_id,vrc,bh->choice_count);
     fflush(stderr);
    }
   }
  }
 }
 {
  const Se64CoopReviveCtrl64*rv=&se64_coop_client_loop64.revive;
  if(rv->stats.essential_arms!=se64_coop_revive_logged_arms64){
   se64_coop_revive_logged_arms64=rv->stats.essential_arms;
   fprintf(stderr,"[se64-coop-revive] essential_armed count=%llu orig=%u player=0x%llx\n",
    (unsigned long long)rv->stats.essential_arms,(unsigned)rv->orig_essential_bit,
    (unsigned long long)rv->armed_player_va);
   fflush(stderr);
  }
  if(rv->stats.essential_restores!=se64_coop_revive_logged_restores64){
   se64_coop_revive_logged_restores64=rv->stats.essential_restores;
   fprintf(stderr,"[se64-coop-revive] essential_restored count=%llu orig=%u\n",
    (unsigned long long)rv->stats.essential_restores,(unsigned)rv->orig_essential_bit);
   fflush(stderr);
  }
 }
 if(se64_coop_client_loop64.active.enabled){
  const Se64CoopActiveStats64*as=&se64_coop_client_loop64.active.stats;
  if(as->puppets_spawned!=se64_coop_active_logged_spawns64){
   se64_coop_active_logged_spawns64=as->puppets_spawned;
   for(uint32_t i=0u;i<SE64_COOP_MAX_REMOTE_PLAYERS;++i){
    const Se64CoopActivePuppet64*p=&se64_coop_client_loop64.active.puppets[i];
    if(p->active){
     fprintf(stderr,"[se64-coop-active] puppet_spawned slot=%u pid=%u base=0x%08x handle=0x%08x refr=0x%llx fid=0x%08x ai_off=%u pos=(%.1f,%.1f,%.1f)\n",
      (unsigned)i,p->player_id,p->base_form_id,p->ref_handle,
      (unsigned long long)p->refr_va,p->refr_form_id,(unsigned)p->ai_disabled,
      (double)p->last_applied_pos[0],(double)p->last_applied_pos[1],(double)p->last_applied_pos[2]);
    }
   }
   fflush(stderr);
  }
  if(as->puppets_despawned!=se64_coop_active_logged_despawns64){
   se64_coop_active_logged_despawns64=as->puppets_despawned;
   fprintf(stderr,"[se64-coop-active] puppet_despawned total=%llu active_now=%u\n",
    (unsigned long long)as->puppets_despawned,
    se64_act_active_puppet_count_(&se64_coop_client_loop64.active));
   fflush(stderr);
  }
  if(as->npcs_ai_disabled!=se64_coop_active_logged_npc_ai64){
   se64_coop_active_logged_npc_ai64=as->npcs_ai_disabled;
   fprintf(stderr,"[se64-coop-active] npc_ai_disabled total=%llu active_mirrored=%u\n",
    (unsigned long long)as->npcs_ai_disabled,
    se64_act_mirrored_npc_count_(&se64_coop_client_loop64.active));
   fflush(stderr);
  }
  if(as->npcs_ai_restored!=se64_coop_active_logged_npc_rest64){
   se64_coop_active_logged_npc_rest64=as->npcs_ai_restored;
   fprintf(stderr,"[se64-coop-active] npc_ai_restored total=%llu\n",
    (unsigned long long)as->npcs_ai_restored);
   fflush(stderr);
  }
  if(as->puppet_pos_calls!=se64_coop_active_logged_pmoves64&&
     (as->puppet_pos_calls<=30u||as->puppet_pos_calls%10u==0u)){
   se64_coop_active_logged_pmoves64=as->puppet_pos_calls;
   for(uint32_t i=0u;i<SE64_COOP_MAX_REMOTE_PLAYERS;++i){
    const Se64CoopActivePuppet64*p=&se64_coop_client_loop64.active.puppets[i];
    if(p->active&&p->refr_va){
     float lx=0.0f,ly=0.0f,lz=0.0f;
     (void)se64_wh_try_load_f32(call_cpu,p->refr_va+SE64_WH_OFF_REFR_POSITION+0u,&lx);
     (void)se64_wh_try_load_f32(call_cpu,p->refr_va+SE64_WH_OFF_REFR_POSITION+4u,&ly);
     (void)se64_wh_try_load_f32(call_cpu,p->refr_va+SE64_WH_OFF_REFR_POSITION+8u,&lz);
     const float*tp=se64_coop_client_loop64.remote_poses[i].pos;
     float ex=lx-tp[0],ey=ly-tp[1],ez=lz-tp[2];
     float err=sqrtf(ex*ex+ey*ey+ez*ez);
     fprintf(stderr,"[se64-coop-active] puppet_track move#%llu slot=%u pid=%u fid=0x%08x live=(%.2f,%.2f,%.2f) tgt=(%.2f,%.2f,%.2f) err=%.3fu\n",
      (unsigned long long)p->move_calls,(unsigned)i,p->player_id,p->refr_form_id,
      (double)lx,(double)ly,(double)lz,(double)tp[0],(double)tp[1],(double)tp[2],(double)err);
    }
   }
   fflush(stderr);
  }
  if(as->npc_pos_calls!=se64_coop_active_logged_nmoves64&&
     (as->npc_pos_calls<=20u||as->npc_pos_calls%10u==0u)){
   se64_coop_active_logged_nmoves64=as->npc_pos_calls;
   for(uint32_t i=0u;i<SE64_COOP_MAX_MIRRORED_NPCS;++i){
    const Se64CoopActiveMirroredNpc64*mn=&se64_coop_client_loop64.active.npcs[i];
    if(mn->occupied&&mn->actor_va){
     float lx=0.0f,ly=0.0f,lz=0.0f;
     (void)se64_wh_try_load_f32(call_cpu,mn->actor_va+SE64_WH_OFF_REFR_POSITION+0u,&lx);
     (void)se64_wh_try_load_f32(call_cpu,mn->actor_va+SE64_WH_OFF_REFR_POSITION+4u,&ly);
     (void)se64_wh_try_load_f32(call_cpu,mn->actor_va+SE64_WH_OFF_REFR_POSITION+8u,&lz);
     float ex=lx-mn->last_applied_pos[0],ey=ly-mn->last_applied_pos[1],ez=lz-mn->last_applied_pos[2];
     float err=sqrtf(ex*ex+ey*ey+ez*ez);
     fprintf(stderr,"[se64-coop-active] npc_track move#%llu fid=0x%08x live=(%.2f,%.2f,%.2f) tgt=(%.2f,%.2f,%.2f) err=%.3fu\n",
      (unsigned long long)mn->move_calls,mn->net_id,
      (double)lx,(double)ly,(double)lz,
      (double)mn->last_applied_pos[0],(double)mn->last_applied_pos[1],(double)mn->last_applied_pos[2],(double)err);
     break;
    }
   }
   fflush(stderr);
  }
 }
 const Se64CoopHudState*h=se64_coop_client_hud64(&se64_coop_client_loop64);
 if(!se64_coop_client_welcome_logged64&&h->welcomed){
  se64_coop_client_welcome_logged64=1;
  fprintf(stderr,"[se64-coop-client] welcomed pid=%u slot=%u auth=%u world=%s\n",
   h->local_player_id,(unsigned)h->local_slot,h->authority_player_id,h->world_name);
  fflush(stderr);
 }
 if(se64_coop_client_last_log_ns64==0u||
    (now_ns>=se64_coop_client_last_log_ns64&&
     (now_ns-se64_coop_client_last_log_ns64)>=UINT64_C(2000000000))){
  se64_coop_client_last_log_ns64=now_ns;
  float rpx=0.0f,rpy=0.0f,rpz=0.0f;
  uint32_t rpid=0u;
  for(uint32_t i=0u;i<SE64_COOP_MAX_REMOTE_PLAYERS;++i){
   if(se64_coop_client_loop64.remote_poses[i].valid){
    rpid=se64_coop_client_loop64.remote_poses[i].entity_id;
    rpx=se64_coop_client_loop64.remote_poses[i].pos[0];
    rpy=se64_coop_client_loop64.remote_poses[i].pos[1];
    rpz=se64_coop_client_loop64.remote_poses[i].pos[2];
    break;
   }
  }
   const char*last_chat=h->chat_count?h->chat_lines[h->chat_count-1u].text:"";
   fprintf(stderr,
    "[se64-coop-client] hud conn=%u hz=%u cell=0x%x pos=(%.1f,%.1f,%.1f) hp=%u "
    "tx=%llu rx=%llu online=%u remote_pid=%u rpos=(%.1f,%.1f,%.1f) "
    "leash=%u/%us/f=%u chat_n=%u last_chat=\"%s\" grants=%u "
    "act=%u esp=%u pup=%u mnpc=%u eq=%llu app=%llu nino=%llu\n",
    (unsigned)h->connected,(unsigned)h->current_send_hz,
    se64_coop_client_loop64.last_cell_form_id,
    (double)se64_coop_client_loop64.last_pos[0],
    (double)se64_coop_client_loop64.last_pos[1],
    (double)se64_coop_client_loop64.last_pos[2],
    (unsigned)se64_coop_client_loop64.last_health_pct,
    (unsigned long long)h->state_tx,(unsigned long long)h->state_rx,
    (unsigned)h->online_count,rpid,(double)rpx,(double)rpy,(double)rpz,
    (unsigned)h->leash_active,h->leash_warning_seconds,(unsigned)h->frozen_view,
    (unsigned)h->chat_count,last_chat,h->pending_item_grants,
    (unsigned)h->active_actors_enabled,(unsigned)h->esp_found,
    h->puppets_active,h->mirrored_npcs_active,
    (unsigned long long)se64_coop_client_loop64.active.pvis_stats.equip_calls,
    (unsigned long long)se64_coop_client_loop64.active.pvis_stats.appearance_applies,
    (unsigned long long)se64_coop_client_loop64.active.pvis_stats.ninode_updates);
   fflush(stderr);
 }
}
'''

INIT_ANCHOR = '    se64_nt_early_bands64(argc,argv);\n'

PRESENT_STD_ANCHOR = (
    '  if(!rc&&!c->error&&(int32_t)c->r[0]>=0&&child_after_strict_prefix&&child_script_present())'
    '{fprintf(stderr,"script_events_failed explicit_test_profile_stop=1\\n");return c->error=SE_TARGET;}\n'
)

PRESENT_TF_ANCHOR = (
    '  {const char*vsync_profile=getenv("SE64_PRESENT_VSYNC");\n'
    '   if(se64_bridge_tf_pacer64(sync,vsync_profile&&vsync_profile[0]==\'1\'&&!vsync_profile[1]))'
    'return c->error?c->error:(c->error=SE_TARGET);}\n'
)

EXIT_ARMED_ANCHORS = (
    '    if(child_dispatch_armed){se64_wh_driver_destroy64();if(!main_guest_turn.held)_exit(8);',
    '    if(child_dispatch_armed){if(!main_guest_turn.held)_exit(8);',
)

EXIT_PREFIX_ANCHORS = (
    '    free(static_original);static_original=NULL;'
    'if(se_identity_release64(bytes,(uint64_t)size))abort();fclose(input);return fclose(output)?5:0;\n',
    '    free(static_original);static_original=NULL;'
    'free(bytes);fclose(input);return fclose(output)?5:0;\n',
)

PRESENT_CALL = (
    '  if(!rc&&!c->error&&child_after_strict_prefix)'
    '{se64_coop_client_driver_on_present64(c,(uint64_t)t1.tv_sec*UINT64_C(1000000000)+(uint64_t)t1.tv_nsec);}\n'
)


def once(text: str, old: str, new: str, label: str) -> str:
    n = text.count(old)
    if n != 1:
        raise ValueError(f'coop_client_driver_patch64: {label} anchor count {n} != 1')
    return text.replace(old, new, 1)


def patch(text: str) -> str:
    if '#include "coop/coop_client_loop64.h"' in text:
        raise ValueError('coop_client_driver_patch64: already patched')
    text = once(text, INC_ANCHOR, INC_ANCHOR + COOP_CLIENT_BLOCK, 'nt_turnfree_block64.h')
    text = once(text, INIT_ANCHOR, INIT_ANCHOR + '    se64_coop_client_driver_init64();\n', 'se64_nt_early_bands64')
    text = once(text, PRESENT_STD_ANCHOR, PRESENT_STD_ANCHOR + PRESENT_CALL, 'standard Present')
    text = once(text, PRESENT_TF_ANCHOR, PRESENT_CALL + PRESENT_TF_ANCHOR, 'turn-free bridge_tf Present')

    patched_exit = False
    for anchor in EXIT_ARMED_ANCHORS:
        if text.count(anchor) == 1:
            repl = anchor.replace(
                'if(!main_guest_turn.held)_exit(8);',
                'se64_coop_client_driver_destroy64(main_guest_turn.held?&c:NULL);if(!main_guest_turn.held)_exit(8);',
                1,
            )
            text = text.replace(anchor, repl, 1)
            patched_exit = True
            break
    if not patched_exit:
        raise ValueError('coop_client_driver_patch64: armed exit anchor not found uniquely')

    patched_prefix_exit = False
    for anchor in EXIT_PREFIX_ANCHORS:
        if text.count(anchor) == 1:
            text = text.replace(anchor, '    se64_coop_client_driver_destroy64(NULL);\n' + anchor, 1)
            patched_prefix_exit = True
            break
    if not patched_prefix_exit:
        raise ValueError('coop_client_driver_patch64: prefix exit anchor not found uniquely')
    return text


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit('usage: coop_client_driver_patch64.py <in.c> <out.c>')
    src = open(sys.argv[1]).read()
    out = patch(src)
    open(sys.argv[2], 'w').write(out)
    print('coop_client_driver_patch64: OK')
