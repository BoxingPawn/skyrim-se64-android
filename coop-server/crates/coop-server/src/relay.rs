//! Authority filter and routing table for reliable messages (pure, unit-tested).
//!
//! * player-owned messages may only describe the sender (the server stamps the player id);
//! * world-mutating messages only from the lease holder with the current lease epoch;
//! * guest requests are routed to the authority only;
//! * server-only messages from clients are protocol violations.

use coop_proto::msg::Msg;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Route {
    /// To every other online member.
    Broadcast,
    /// Authority world mutation: append to the delta log, then broadcast.
    Delta,
    /// To the lease holder only.
    ToAuthority,
    /// To one player.
    ToPlayer(u32),
    /// Shared-container lease handling in the server.
    ContainerOpen,
    ContainerClose,
    /// Guest container change: only valid for the lease holder; then to the authority.
    ContainerDeltaGuest,
    /// Authority item grant: persisted in target player's durable pending queue and delivered.
    ItemGrant,
    /// Player acknowledges receipt/application of a pending ItemGrant.
    ItemGrantAck,
    /// Server-arbitrated downed / revive / out state machine (COOP-PLAN §6.7).
    PlayerDowned,
    ReviveStart,
    ReviveCancel,
    ReviveDone,
    PlayerOut,
    /// Server-arbitrated NPC dialogue lock table & holder-gated subtitles (COOP-PLAN §2.2b).
    DialogueLockRequest,
    DialogueLockRelease,
    DialogueLockGrant,
    DialogueTopic,
    /// BG3-style shared co-op dialogue sessions ("Zuhören" / eavesdrop, choices & voting).
    DialogueSessionStart,
    DialogueLine,
    DialogueChoices,
    DialogueVote,
    DialogueChoicePicked,
    DialogueListenToggle,
    DialogueSessionEnd,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Deny {
    /// Not a client message at all, or a forged identity: strike.
    Violation(&'static str),
    /// World mutation from a non-holder / stale epoch: drop + Notice STALE_EPOCH, no strike.
    NotAuthority,
    /// Allowed in principle but not supported in this phase.
    Unsupported,
}

pub struct Sender {
    pub player_id: u32,
    pub is_holder: bool,
    /// Envelope lease epoch equals the current lease epoch.
    pub epoch_ok: bool,
}

impl Sender {
    fn authority(&self) -> Result<(), Deny> {
        if self.is_holder && self.epoch_ok {
            Ok(())
        } else {
            Err(Deny::NotAuthority)
        }
    }
}

fn own(field: &mut u32, me: u32) -> Result<(), Deny> {
    if *field == 0 || *field == me {
        *field = me;
        Ok(())
    } else {
        Err(Deny::Violation("message about another player"))
    }
}

/// Decide how to route a World/Chat-channel message from `s`. May stamp sender fields.
pub fn authorize(m: &mut Msg, s: &Sender) -> Result<Route, Deny> {
    let me = s.player_id;
    use Msg::*;
    match m {
        // ---- player-owned: about the sender only
        Equipment(x) => own(&mut x.player_id, me).map(|_| Route::Broadcast),
        CellChange(x) => own(&mut x.player_id, me).map(|_| Route::Broadcast),
        CharacterAppearance(x) => own(&mut x.player_id, me).map(|_| Route::Broadcast),
        AnimEvent(x) => own(&mut x.player_id, me).map(|_| Route::Broadcast),
        PlayerDowned(x) => {
            if x.player_id == 0 || x.player_id == me {
                x.player_id = me;
                Ok(Route::PlayerDowned)
            } else if s.is_holder && s.epoch_ok {
                Ok(Route::PlayerDowned)
            } else {
                Err(Deny::Violation("message about another player"))
            }
        }
        PlayerOut(x) => {
            if x.player_id == 0 || x.player_id == me {
                x.player_id = me;
                Ok(Route::PlayerOut)
            } else if s.is_holder && s.epoch_ok {
                Ok(Route::PlayerOut)
            } else {
                Err(Deny::Violation("message about another player"))
            }
        }
        ReviveStart(x) => own(&mut x.reviver, me).map(|_| Route::ReviveStart),
        ReviveCancel(x) => own(&mut x.reviver, me).map(|_| Route::ReviveCancel),
        ReviveDone(x) => {
            if x.target == me || (x.target == 0 && x.reviver == 0) {
                x.target = me;
                Ok(Route::ReviveDone)
            } else if x.reviver == me || (x.reviver == 0 && x.target != 0) {
                x.reviver = me;
                Ok(Route::ReviveDone)
            } else {
                Err(Deny::Violation("message about another player"))
            }
        }
        SpellCast(x) => {
            if s.is_holder && s.epoch_ok && x.caster != 0 {
                Ok(Route::Broadcast) // the authority casts for NPCs too
            } else {
                own(&mut x.caster, me).map(|_| Route::Broadcast)
            }
        }
        HealthUpdate(x) => {
            if x.target == me {
                Ok(Route::Broadcast)
            } else {
                s.authority().map(|_| Route::Broadcast)
            }
        }
        Death(x) => {
            if x.target == me {
                Ok(Route::Broadcast)
            } else {
                s.authority().map(|_| Route::Broadcast)
            }
        }
        Chat(x) => {
            x.player_id = me;
            Ok(Route::Broadcast)
        }
        Ping(x) => {
            x.player_id = me;
            Ok(Route::Broadcast)
        }
        DialogueLockRelease(_) => Ok(Route::DialogueLockRelease),
        DialogueTopic(_) => Ok(Route::DialogueTopic),
        DialogueSessionStart(x) => {
            x.speaker_player_id = me;
            Ok(Route::DialogueSessionStart)
        }
        DialogueLine(x) => {
            x.speaker_player_id = me;
            Ok(Route::DialogueLine)
        }
        DialogueChoices(_) => Ok(Route::DialogueChoices),
        DialogueVote(x) => {
            x.voter_player_id = me;
            Ok(Route::DialogueVote)
        }
        DialogueChoicePicked(x) => {
            x.speaker_player_id = me;
            Ok(Route::DialogueChoicePicked)
        }
        DialogueListenToggle(x) => {
            x.player_id = me;
            Ok(Route::DialogueListenToggle)
        }
        DialogueSessionEnd(x) => {
            x.speaker_player_id = me;
            Ok(Route::DialogueSessionEnd)
        }

        // ---- guest -> authority requests
        HitRequest(x) => {
            if s.is_holder {
                return Err(Deny::Violation("the authority applies hits locally"));
            }
            own(&mut x.attacker, me).map(|_| Route::ToAuthority)
        }
        ActivateRequest(x) => req(s, &mut x.requester),
        PickupRequest(x) => req(s, &mut x.requester),
        DialogueLockRequest(x) => {
            x.requester = me;
            Ok(Route::DialogueLockRequest)
        }
        QuestStageRequest(x) => req(s, &mut x.requester),
        ContainerOpenRequest(x) => {
            x.requester = me;
            Ok(Route::ContainerOpen)
        }
        ContainerClose(x) => {
            x.by_player = me;
            Ok(Route::ContainerClose)
        }
        ContainerDelta(x) => {
            if s.is_holder && s.epoch_ok {
                if x.by_player == 0 {
                    x.by_player = me;
                }
                Ok(Route::Delta)
            } else if s.is_holder {
                Err(Deny::NotAuthority)
            } else {
                x.by_player = me;
                Ok(Route::ContainerDeltaGuest)
            }
        }

        // ---- authority only, logged as deltas
        QuestStage(_) | QuestObjective(_) | GlobalVar(_) | RefState(_) | WorldTime(_) | ActivateResult(_)
        | PickupResult(_) | DropItem(_) => s.authority().map(|_| Route::Delta),
        // ---- authority only, not logged
        DialogueLockGrant(_) => s.authority().map(|_| Route::DialogueLockGrant),
        QuestSnapshot(_) | ContainerLease(_) => {
            s.authority().map(|_| Route::Broadcast)
        }
        PlayerHit(x) => {
            let v = x.victim_player;
            s.authority().map(|_| Route::ToPlayer(v))
        }
        LiveState(x) => {
            let v = x.for_player;
            s.authority().map(|_| Route::ToPlayer(v))
        }
        ItemGrant(_) => s.authority().map(|_| Route::ItemGrant),
        ItemGrantAck(_) => Ok(Route::ItemGrantAck),

        // ---- server-decided (S2/H2) or server-only
        PartyWipe(_) | LeashWarning(_) | LeashCleared(_) | JoinGroupOffer(_) => {
            Err(Deny::Violation("server-only message"))
        }
        _ => Err(Deny::Violation("message not allowed on this channel")),
    }
}

fn req(s: &Sender, requester: &mut u32) -> Result<Route, Deny> {
    if s.is_holder {
        return Err(Deny::Violation("the authority decides locally"));
    }
    *requester = s.player_id;
    Ok(Route::ToAuthority)
}

#[cfg(test)]
mod tests {
    use super::*;
    use coop_proto::pb;

    fn guest() -> Sender {
        Sender { player_id: 2, is_holder: false, epoch_ok: false }
    }
    fn holder(epoch_ok: bool) -> Sender {
        Sender { player_id: 1, is_holder: true, epoch_ok }
    }

    fn authority_only_samples() -> Vec<Msg> {
        vec![
            pb::QuestStage::default().into(),
            pb::QuestObjective::default().into(),
            pb::GlobalVar::default().into(),
            pb::RefState::default().into(),
            pb::WorldTime::default().into(),
            pb::ActivateResult::default().into(),
            pb::PickupResult::default().into(),
            pb::DropItem::default().into(),
            pb::DialogueLockGrant::default().into(),
            pb::QuestSnapshot::default().into(),
            pb::ContainerLease::default().into(),
            pb::PlayerHit { victim_player: 2, ..Default::default() }.into(),
            pb::LiveState { for_player: 2, ..Default::default() }.into(),
            pb::HealthUpdate { target: 77, ..Default::default() }.into(),
            pb::Death { target: 77, ..Default::default() }.into(),
            pb::ItemGrant { target_player_id: 2, count: 1, ..Default::default() }.into(),
        ]
    }

    #[test]
    fn every_authority_type_rejected_from_guest_and_stale_holder() {
        for m in authority_only_samples() {
            let t = m.msg_type();
            assert_eq!(authorize(&mut m.clone(), &guest()), Err(Deny::NotAuthority), "{t:?} from guest");
            assert_eq!(authorize(&mut m.clone(), &holder(false)), Err(Deny::NotAuthority), "{t:?} stale epoch");
            assert!(authorize(&mut m.clone(), &holder(true)).is_ok(), "{t:?} from holder");
        }
    }

    #[test]
    fn deltas_are_logged() {
        assert_eq!(authorize(&mut pb::QuestStage::default().into(), &holder(true)), Ok(Route::Delta));
        assert_eq!(authorize(&mut pb::WorldTime::default().into(), &holder(true)), Ok(Route::Delta));
        let mut own_cd: Msg = pb::ContainerDelta { by_player: 0, ..Default::default() }.into();
        assert_eq!(authorize(&mut own_cd, &holder(true)), Ok(Route::Delta));
        assert!(matches!(own_cd, Msg::ContainerDelta(ref d) if d.by_player == 1));
        let mut guest_cd: Msg = pb::ContainerDelta { by_player: 2, ..Default::default() }.into();
        assert_eq!(authorize(&mut guest_cd, &holder(true)), Ok(Route::Delta));
        assert!(matches!(guest_cd, Msg::ContainerDelta(ref d) if d.by_player == 2));
        assert_eq!(authorize(&mut pb::ContainerDelta::default().into(), &guest()), Ok(Route::ContainerDeltaGuest));
    }

    #[test]
    fn player_owned_stamped_and_forgery_rejected() {
        let mut m: Msg = pb::Equipment { player_id: 0, ..Default::default() }.into();
        assert_eq!(authorize(&mut m, &guest()), Ok(Route::Broadcast));
        assert!(matches!(m, Msg::Equipment(ref e) if e.player_id == 2));
        let mut forged: Msg = pb::CellChange { player_id: 3, ..Default::default() }.into();
        assert!(matches!(authorize(&mut forged, &guest()), Err(Deny::Violation(_))));
        let mut chat: Msg = pb::Chat { player_id: 9, text: "x".into() }.into();
        authorize(&mut chat, &guest()).unwrap();
        assert!(matches!(chat, Msg::Chat(ref c) if c.player_id == 2));

        let mut anim: Msg = pb::AnimEvent { player_id: 0, event_id: 3, flags: 1, form_id: 0x12eb7, tick: 10 }.into();
        assert_eq!(authorize(&mut anim, &guest()), Ok(Route::Broadcast));
        assert!(matches!(anim, Msg::AnimEvent(ref a) if a.player_id == 2));
        let mut forged_anim: Msg = pb::AnimEvent { player_id: 99, event_id: 3, ..Default::default() }.into();
        assert!(matches!(authorize(&mut forged_anim, &guest()), Err(Deny::Violation(_))));

        let mut sc: Msg = pb::SpellCast { caster: 0, hand: 1, phase: 0, ..Default::default() }.into();
        assert_eq!(authorize(&mut sc, &guest()), Ok(Route::Broadcast));
        assert!(matches!(sc, Msg::SpellCast(ref s) if s.caster == 2));
        let mut forged_sc: Msg = pb::SpellCast { caster: 99, hand: 1, phase: 0, ..Default::default() }.into();
        assert!(matches!(authorize(&mut forged_sc, &guest()), Err(Deny::Violation(_))));
    }

    #[test]
    fn requests_go_to_authority() {
        for mut m in [
            Msg::from(pb::ActivateRequest::default()),
            pb::PickupRequest::default().into(),
            pb::QuestStageRequest::default().into(),
            pb::HitRequest::default().into(),
        ] {
            assert_eq!(authorize(&mut m, &guest()), Ok(Route::ToAuthority));
        }
    }

    #[test]
    fn server_arbitrated_gameplay_and_dialogue_routes() {
        // Dialogue lock requests & releases & topics are server-arbitrated for both guest and holder.
        let mut req: Msg = pb::DialogueLockRequest::default().into();
        assert_eq!(authorize(&mut req, &guest()), Ok(Route::DialogueLockRequest));
        assert_eq!(authorize(&mut pb::DialogueLockRequest::default().into(), &holder(true)), Ok(Route::DialogueLockRequest));
        assert_eq!(authorize(&mut pb::DialogueLockRelease::default().into(), &guest()), Ok(Route::DialogueLockRelease));
        assert_eq!(authorize(&mut pb::DialogueTopic::default().into(), &guest()), Ok(Route::DialogueTopic));

        // BG3 shared dialogue routes stamp sender identity and work for both guest and holder.
        let mut ds: Msg = pb::DialogueSessionStart { speaker_player_id: 99, ..Default::default() }.into();
        assert_eq!(authorize(&mut ds, &guest()), Ok(Route::DialogueSessionStart));
        assert!(matches!(ds, Msg::DialogueSessionStart(x) if x.speaker_player_id == 2));
        let mut dl: Msg = pb::DialogueLine { speaker_player_id: 99, ..Default::default() }.into();
        assert_eq!(authorize(&mut dl, &holder(true)), Ok(Route::DialogueLine));
        assert!(matches!(dl, Msg::DialogueLine(x) if x.speaker_player_id == 1));
        assert_eq!(authorize(&mut pb::DialogueChoices::default().into(), &guest()), Ok(Route::DialogueChoices));
        let mut dv: Msg = pb::DialogueVote { voter_player_id: 99, ..Default::default() }.into();
        assert_eq!(authorize(&mut dv, &guest()), Ok(Route::DialogueVote));
        assert!(matches!(dv, Msg::DialogueVote(x) if x.voter_player_id == 2));
        let mut dp: Msg = pb::DialogueChoicePicked { speaker_player_id: 99, ..Default::default() }.into();
        assert_eq!(authorize(&mut dp, &holder(true)), Ok(Route::DialogueChoicePicked));
        assert!(matches!(dp, Msg::DialogueChoicePicked(x) if x.speaker_player_id == 1));
        let mut dtog: Msg = pb::DialogueListenToggle { player_id: 99, ..Default::default() }.into();
        assert_eq!(authorize(&mut dtog, &guest()), Ok(Route::DialogueListenToggle));
        assert!(matches!(dtog, Msg::DialogueListenToggle(x) if x.player_id == 2));
        let mut dend: Msg = pb::DialogueSessionEnd { speaker_player_id: 99, ..Default::default() }.into();
        assert_eq!(authorize(&mut dend, &guest()), Ok(Route::DialogueSessionEnd));
        assert!(matches!(dend, Msg::DialogueSessionEnd(x) if x.speaker_player_id == 2));

        // Downed / revive / out routes + forgery checks.
        let mut pd: Msg = pb::PlayerDowned { player_id: 0, ..Default::default() }.into();
        assert_eq!(authorize(&mut pd, &guest()), Ok(Route::PlayerDowned));
        assert!(matches!(pd, Msg::PlayerDowned(d) if d.player_id == 2));
        // Authority with current epoch may report a player downed; guest cannot forge another player.
        assert_eq!(authorize(&mut pb::PlayerDowned { player_id: 3, ..Default::default() }.into(), &holder(true)), Ok(Route::PlayerDowned));
        assert!(matches!(authorize(&mut pb::PlayerDowned { player_id: 3, ..Default::default() }.into(), &guest()), Err(Deny::Violation(_))));
        // ReviveDone allowed from target OR reviver.
        let mut rd_target: Msg = pb::ReviveDone { target: 2, reviver: 1, health_pct: 0.3 }.into();
        assert_eq!(authorize(&mut rd_target, &guest()), Ok(Route::ReviveDone));
        let mut rd_reviver: Msg = pb::ReviveDone { target: 3, reviver: 2, health_pct: 0.3 }.into();
        assert_eq!(authorize(&mut rd_reviver, &guest()), Ok(Route::ReviveDone));
        let mut rd_forged: Msg = pb::ReviveDone { target: 3, reviver: 4, health_pct: 0.3 }.into();
        assert!(matches!(authorize(&mut rd_forged, &guest()), Err(Deny::Violation(_))));
    }

    #[test]
    fn server_only_types_are_violations() {
        for mut m in [
            Msg::from(pb::PartyWipe::default()),
            pb::LeashWarning::default().into(),
            pb::LeashCleared::default().into(),
            pb::JoinGroupOffer::default().into(),
            pb::Welcome::default().into(),
            pb::AuthorityGrant::default().into(),
            pb::DeltaTail::default().into(),
            pb::WorldInfo::default().into(),
        ] {
            assert!(matches!(authorize(&mut m, &holder(true)), Err(Deny::Violation(_))));
        }
    }

    #[test]
    fn guest_may_report_own_health_only() {
        assert!(authorize(&mut pb::HealthUpdate { target: 2, ..Default::default() }.into(), &guest()).is_ok());
        assert_eq!(authorize(&mut pb::HealthUpdate { target: 3, ..Default::default() }.into(), &guest()), Err(Deny::NotAuthority));
    }
}
