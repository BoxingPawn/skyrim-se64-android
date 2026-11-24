//! Property tests: decoders never panic on arbitrary bytes; encode/decode roundtrips.

use coop_proto::datagram::*;
use coop_proto::frame::*;
use coop_proto::msg::Msg;
use coop_proto::pb;
use proptest::prelude::*;

fn arb_ps() -> impl Strategy<Value = PlayerState> {
    (
        any::<u64>(),
        any::<u32>(),
        any::<u8>(),
        prop::array::uniform3(-1.0e6f32..1.0e6),
        (-10.0f32..10.0, -10.0f32..10.0),
        prop::array::uniform3(any::<i16>()),
        (any::<u8>(), any::<u8>(), any::<u16>()),
        prop::collection::vec((any::<u8>(), any::<u16>()), 0..=8),
        (0u16..=10000, 0u16..=10000, 0u16..=10000),
    )
        .prop_map(|(t, cell, fl, pos, (rz, rx), vel, (md, sp, an), vars, (h, m, s))| PlayerState {
            sample_time_us: t,
            cell,
            flags: fl,
            pos,
            rot_z: rz,
            rot_x: rx,
            vel,
            move_dir: md,
            speed: sp,
            anim_state_id: an,
            anim_vars: vars.into_iter().map(|(index, value)| AnimVar { index, value }).collect(),
            health_pct: h,
            magicka_pct: m,
            stamina_pct: s,
        })
}

proptest! {
    #![proptest_config(ProptestConfig::with_cases(2000))]

    #[test]
    fn datagram_decode_arbitrary_never_panics(b in prop::collection::vec(any::<u8>(), 0..1200)) {
        if let Ok(d) = Datagram::decode(&b) {
            // A successful decode must re-encode to the same bytes (canonical format).
            prop_assert_eq!(d.encode(), b);
            let _ = coop_proto::validate::datagram(&d);
        }
    }

    #[test]
    fn datagram_tagged_garbage_never_panics(tag in 1u8..=4, rest in prop::collection::vec(any::<u8>(), 0..1200)) {
        let mut b = vec![tag, 0, 0, 0, 0, 0, 0, 0];
        b.extend(rest);
        let _ = Datagram::decode(&b);
    }

    #[test]
    fn player_state_roundtrip(ps in arb_ps(), slot in any::<u16>(), tick in any::<u32>()) {
        let d = Datagram { header: Header { tag: Tag::PlayerState, proto_minor: 0, sender_slot: slot, tick }, body: Body::PlayerState(ps) };
        let enc = d.encode();
        prop_assert!(enc.len() <= coop_proto::MAX_DATAGRAM);
        prop_assert_eq!(Datagram::decode(&enc).unwrap(), d);
    }

    #[test]
    fn npc_roundtrip(v in prop::collection::vec((any::<u32>(), arb_ps()), 1..=12)) {
        let d = Datagram { header: Header { tag: Tag::NpcState, proto_minor: 0, sender_slot: 0, tick: 1 },
            body: Body::NpcState(v.into_iter().map(|(net_id, state)| NpcEntry { net_id, state }).collect()) };
        let enc = d.encode();
        prop_assert!(enc.len() <= coop_proto::MAX_DATAGRAM);
        prop_assert_eq!(Datagram::decode(&enc).unwrap(), d);
    }

    #[test]
    fn envelope_decode_arbitrary_never_panics(b in prop::collection::vec(any::<u8>(), 0..4096)) {
        if let Ok(env) = decode_envelope(&b) {
            if let Ok(m) = Msg::from_envelope(&env) {
                let _ = coop_proto::validate::message(&m);
            }
        }
    }

    #[test]
    fn msg_payload_arbitrary_never_panics(t in 0u32..120, b in prop::collection::vec(any::<u8>(), 0..2048)) {
        if let Ok(m) = Msg::decode(t, &b) {
            let _ = coop_proto::validate::message(&m);
            // Re-encode must decode to the same message.
            prop_assert_eq!(Msg::decode(t, &m.encode_payload()).unwrap(), m);
        }
    }

    #[test]
    fn framer_arbitrary_chunks_never_panic(b in prop::collection::vec(any::<u8>(), 0..8192), cut in 1usize..64) {
        let mut d = FrameDecoder::new();
        for c in b.chunks(cut) {
            d.push(c);
            loop {
                match d.next_frame() { Ok(Some(_)) => continue, _ => break }
            }
        }
    }

    #[test]
    fn framer_roundtrip_any_split(texts in prop::collection::vec("[a-z]{1,40}", 1..20), cut in 1usize..32) {
        let mut wire = Vec::new();
        let msgs: Vec<Msg> = texts.iter().map(|t| Msg::Chat(pb::Chat { player_id: 3, text: t.clone() })).collect();
        for (i, m) in msgs.iter().enumerate() { wire.extend(encode_frame(&m.to_envelope(i as u64 + 1))); }
        let mut d = FrameDecoder::new();
        let mut got = Vec::new();
        for c in wire.chunks(cut) {
            d.push(c);
            while let Some(env) = d.next_frame().unwrap() { got.push((env.seq, Msg::from_envelope(&env).unwrap())); }
        }
        prop_assert_eq!(got.len(), msgs.len());
        for (i, (seq, m)) in got.into_iter().enumerate() {
            prop_assert_eq!(seq, i as u64 + 1);
            prop_assert_eq!(&m, &msgs[i]);
        }
    }
}

#[test]
fn oversize_frame_rejected() {
    let mut d = FrameDecoder::new();
    d.push(&((coop_proto::MAX_FRAME as u32) + 1).to_le_bytes());
    assert!(matches!(d.next_frame(), Err(FrameError::TooLarge(_))));
    let mut d = FrameDecoder::new();
    d.push(&0u32.to_le_bytes());
    assert_eq!(d.next_frame(), Err(FrameError::Empty));
}

/// Every message type roundtrips through an envelope (codec roundtrip per message).
#[test]
fn every_message_roundtrips() {
    use pb::*;
    let fr = |f| Some(FormRef { form_id: f, plugin_index: 0 });
    let v3 = Some(Vec3 { x: 1.0, y: 2.0, z: 3.0 });
    let all: Vec<Msg> = vec![
        Hello { proto_major: 1, proto_minor: 0, world_compat_hash: vec![7; 32], platform: "bot".into(), build_id: "b".into(), device_model: "m".into(), device_score: 100, can_be_authority: true, display_name: "a".into(), credential: Some(hello::Credential::InviteToken("t".into())), world: String::new(), join_trigger: fr(1) }.into(),
        Welcome { player_id: 1, slot: 0, player_token: vec![1; 32], server_time_us: 9, world: Some(WorldInfo::default()), has_character: false, proto_minor: 0 }.into(),
        Reject { code: RejectCode::Full as i32, detail: "x".into() }.into(),
        WorldInfo { world_id: 1, name: "w".into(), online: vec![Member { player_id: 1, slot: 0, name: "a".into(), role: Role::Authority as i32, rtt_ms: 3, platform: "bot".into(), downed: false, kind: 0 }], authority_player_id: 1, lease_epoch: 2, snapshot_rev: 3, snapshot_sha: vec![0; 32], delta_seq: 4, state: WorldState::Active as i32, snapshot_covers_delta_seq: 1 }.into(),
        PlayerJoined { m: Some(Member::default()), app: None }.into(), PlayerLeft { player_id: 2, reason: LeftReason::Timeout as i32 }.into(),
        JoinReady {}.into(), Leave { reason: 0 }.into(), Kick { player_id: 2 }.into(),
        Notice { code: NoticeCode::StaleEpoch as i32, detail: "x".into(), ref_type: 70 }.into(),
        AuthorityGrant { lease_epoch: 2, last_delta_seq: 5, load_snapshot_first: true }.into(),
        AuthorityHandoverBegin { lease_epoch: 2, reason: HandoverReason::Leaving as i32, deadline_ms: 10000 }.into(),
        AuthorityReleased { lease_epoch: 2, final_delta_seq: 6, checkpoint_rev: 4 }.into(),
        AuthorityChanged { new_authority: 2, lease_epoch: 3, reason: ChangeReason::Crash as i32, previous: 1 }.into(),
        SceneBusy { active: true, scene: fr(9) }.into(),
        SnapshotRequest { have_rev: 1, have_sha: vec![2; 32], offset: 0 }.into(), SnapshotOffer { rev: 2, sha: vec![2; 32], size: 9, up_to_date: false, covers_delta_seq: 3 }.into(),
        SnapshotUploadBegin { base_rev: 1, lease_epoch: 2, covers_delta_seq: 3, size: 9, sha: vec![2; 32], game_time: Some(GameTime { game_hour: 8.0, days_passed: 2 }), net_ids: vec![NetObjectMapEntry { net_id: 1, form: fr(2) }] }.into(),
        SnapshotUploadAck { upload_id: 1, next_offset: 0, chunk_size: 32768 }.into(), SnapshotCommitted { rev: 2, sha: vec![2; 32], size: 9, covers_delta_seq: 3 }.into(),
        SnapshotBad { rev: 2, detail: "x".into() }.into(), DeltaTail { from_seq: 1, deltas: vec![Envelope::default()], last: true }.into(),
        LiveState { for_player: 2, npcs: vec![NpcFull { net_id: 1, r#ref: fr(2), pos: v3, rot_z: 0.0, health_pct: 1.0, flags: 0 }], refs: vec![], scenes: vec![], time: None, quests: None }.into(),
        BulkHeader { kind: BulkKind::Snapshot as i32, sha256: vec![2; 32], size: 9, chunk_size: 32768, upload_id: 1, offset: 0, rev: 0 }.into(),
        CharacterUpload { rec: Some(CharacterRecord { schema: 1, name: "a".into(), level: 3, ..Default::default() }), base_rev: 0 }.into(),
        CharacterDownload {}.into(), CharacterStored { rev: 1 }.into(), CharacterRecord { schema: 1, rev: 1, ..Default::default() }.into(),
        Equipment { player_id: 1, right: fr(1), left: fr(2), ammo: None, shout: fr(3), armor: vec![FormRef { form_id: 5, plugin_index: 0 }], revision: 2 }.into(),
        SpellCast { caster: 1, spell: fr(9), hand: 1, phase: 0, target_pos: v3, target: 0, tick: 5 }.into(),
        CellChange { player_id: 1, cell_or_ws: fr(0x3c), pos: v3, rot_z: 1.0, via_load_door: true, door_ref: fr(4) }.into(),
        CharacterAppearance {
            race: fr(0x13746),
            female: false,
            weight: 50.0,
            height: 1.0,
            facegen_morphs: vec![1, 2],
            tint_colors: vec![0x80ff3344],
            hair: fr(1),
            eyes: fr(2),
            name: "a".into(),
            blob_version: 1,
            player_id: 0,
            head_parts: vec![FormRef { form_id: 0x00051618, plugin_index: 0 }],
            hair_color: 0xff442211,
            skin_color: 0xffe0c0a0,
        }.into(),
        AnimEvent { player_id: 1, event_id: 12, flags: 3, form_id: 0x12eb7, tick: 42 }.into(),
        HitRequest { attacker: 1, target: 77, weapon_or_spell: fr(9), damage_local_estimate: 12.5, flags: 1, tick: 5 }.into(),
        HealthUpdate { target: 77, health: 10.0, health_max: 50.0, tick: 5 }.into(), Death { target: 77, killer: 1, tick: 6 }.into(),
        PlayerHit { victim_player: 2, attacker_npc: 77, damage: 5.0, source: fr(9) }.into(),
        PlayerDowned { player_id: 1, killer: 77, pos: v3, bleedout_ms: 90000 }.into(),
        ReviveStart { reviver: 2, target: 1, method: ReviveMethod::Spell as i32 }.into(), ReviveCancel { reviver: 2, target: 1 }.into(),
        ReviveDone { target: 1, health_pct: 0.3, reviver: 2 }.into(), PlayerOut { player_id: 1, reason: OutReason::GaveUp as i32 }.into(),
        PartyWipe { checkpoint_rev: 3, action: WipeAction::RespawnAll as i32 }.into(),
        ActivateRequest { r#ref: fr(4), kind: 1, requester: 0 }.into(), ActivateResult { r#ref: fr(4), allowed: true, new_state: 1, requester: 2 }.into(),
        ContainerOpenRequest { container: fr(4), requester: 0 }.into(), ContainerLease { container: fr(4), holder: 2, granted: true, revision: 1, contents: vec![], requester: 2 }.into(),
        ContainerDelta { container: fr(4), items: vec![ItemDelta { item: fr(5), delta: -1, extra: vec![] }], by_player: 1, revision: 3 }.into(),
        ContainerClose { container: fr(4), revision: 3, by_player: 0 }.into(),
        PickupRequest { world_ref: fr(4), requester: 0 }.into(), PickupResult { world_ref: fr(4), granted: true, to_player: 2 }.into(),
        DropItem { by_player: 1, item: fr(5), count: 1, pos: v3, net_id: 9 }.into(),
        QuestStage { quest: fr(0x3372b), stage: 10, delta_seq: 0 }.into(), QuestStageRequest { quest: fr(1), stage: 20, reason: "trigger".into(), requester: 0 }.into(),
        QuestObjective { quest: fr(1), objective: 10, state: 1 }.into(), GlobalVar { global: fr(0x38), value: 12.0 }.into(),
        RefState { r#ref: fr(4), enabled: true, deleted: false, lock_level: 0, open_state: 1, pos: None }.into(),
        QuestSnapshot { quests: vec![QuestEntry { quest: fr(1), done_stages: vec![5, 10], objectives: vec![] }] }.into(),
        WorldTime { game_hour: 8.0, days_passed: 1, timescale: 20.0, weather: fr(6), weather_override: None }.into(),
        DialogueLockRequest { npc_ref: fr(4), requester: 0 }.into(), DialogueLockGrant { npc_ref: fr(4), player_id: 1, granted: true }.into(),
        DialogueLockRelease { npc_ref: fr(4) }.into(), DialogueTopic { npc_ref: fr(4), topic_info: fr(5) }.into(),
        Chat { player_id: 1, text: "hi".into() }.into(), Ping { pos: v3, cell: fr(1), player_id: 1 }.into(),
        RequestJoin { trigger: fr(7), world: "default".into() }.into(),
        ItemGrant { grant_id: 1, target_player_id: 2, item: fr(0xf), count: 50, extra: vec![], source: GrantSource::GrantQuestStage as i32, quest: fr(0x3372b), client_grant_key: 42 }.into(),
        ItemGrantAck { grant_id: 1 }.into(),
        LeashWarning { player_id: 2, seconds_left: 15, group_pos: v3, group_cell: fr(0x3c), frozen_view: false }.into(),
        LeashCleared { player_id: 2 }.into(),
        JoinGroupOffer { lead_player_id: 1, target_cell: fr(0x133c6), target_pos: v3, door_ref: fr(0x12345) }.into(),
        DialogueSessionStart { session_id: 1, npc_ref: fr(0x13483), speaker_player_id: 1, npc_name: "Orgnar".into(), listener_player_ids: vec![2], auto_listen_nearby: true }.into(),
        DialogueLine { session_id: 1, npc_ref: fr(0x13483), speaker_player_id: 1, topic_form: fr(0x5555), topic_info_form: fr(0x6666), response_index: 0, subtitle_text: "Welcome to the Sleeping Giant Inn.".into(), duration_ms: 3200, emotion_type: 2 }.into(),
        DialogueChoices { session_id: 1, npc_ref: fr(0x13483), choices: vec![DialogueChoice { topic_form: fr(0x7001), topic_info_form: fr(0x7002), prompt_text: "What have you got for sale?".into(), said_before: false }] }.into(),
        DialogueVote { session_id: 1, voter_player_id: 2, topic_form: fr(0x7001), topic_info_form: fr(0x7002) }.into(),
        DialogueChoicePicked { session_id: 1, speaker_player_id: 1, topic_form: fr(0x7001), topic_info_form: fr(0x7002), prompt_text: "What have you got for sale?".into() }.into(),
        DialogueListenToggle { session_id: 1, npc_ref: fr(0x13483), player_id: 2, listening: true }.into(),
        DialogueSessionEnd { session_id: 1, npc_ref: fr(0x13483), speaker_player_id: 1 }.into(),
    ];

    let distinct: std::collections::HashSet<i32> = all.iter().map(|m| m.msg_type() as i32).collect();
    assert_eq!(distinct.len(), 78, "one sample per message type");
    for m in all {
        let env = m.to_envelope(1);
        let mut d = FrameDecoder::new();
        d.push(&encode_frame(&env));
        let back = Msg::from_envelope(&d.next_frame().unwrap().unwrap()).unwrap();
        assert_eq!(back, m);
        assert!(coop_proto::validate::message(&back).is_ok() || matches!(back, Msg::Hello(_)), "{:?}", back.msg_type());
    }
}

#[test]
fn bg3_dialogue_validation_bounds() {
    use coop_proto::validate::{
        message, MAX_DIALOGUE_CHOICES, MAX_DIALOGUE_LISTENERS, MAX_DIALOGUE_NPC_NAME,
        MAX_DIALOGUE_PROMPT, MAX_DIALOGUE_SUBTITLE,
    };
    let fr = |f| Some(pb::FormRef { form_id: f, plugin_index: 0 });

    // DialogueSessionStart: npc_name > 64, control chars, listeners > 8
    assert!(message(&pb::DialogueSessionStart {
        session_id: 1,
        npc_ref: fr(0x13483),
        speaker_player_id: 1,
        npc_name: "a".repeat(MAX_DIALOGUE_NPC_NAME + 1),
        listener_player_ids: vec![],
        auto_listen_nearby: true,
    }.into()).is_err());
    assert!(message(&pb::DialogueSessionStart {
        session_id: 1,
        npc_ref: fr(0x13483),
        speaker_player_id: 1,
        npc_name: "Orgnar\n".into(),
        listener_player_ids: vec![],
        auto_listen_nearby: true,
    }.into()).is_err());
    assert!(message(&pb::DialogueSessionStart {
        session_id: 1,
        npc_ref: fr(0x13483),
        speaker_player_id: 1,
        npc_name: "Orgnar".into(),
        listener_player_ids: (1..=(MAX_DIALOGUE_LISTENERS as u32 + 1)).collect(),
        auto_listen_nearby: true,
    }.into()).is_err());

    // DialogueLine: subtitle_text > 512, control chars
    assert!(message(&pb::DialogueLine {
        session_id: 1,
        npc_ref: fr(0x13483),
        speaker_player_id: 1,
        topic_form: fr(1),
        topic_info_form: fr(2),
        response_index: 0,
        subtitle_text: "x".repeat(MAX_DIALOGUE_SUBTITLE + 1),
        duration_ms: 1000,
        emotion_type: 0,
    }.into()).is_err());
    assert!(message(&pb::DialogueLine {
        session_id: 1,
        npc_ref: fr(0x13483),
        speaker_player_id: 1,
        topic_form: fr(1),
        topic_info_form: fr(2),
        response_index: 0,
        subtitle_text: "bad\x07bell".into(),
        duration_ms: 1000,
        emotion_type: 0,
    }.into()).is_err());

    // DialogueChoices: > 16 choices, prompt_text > 160, control chars
    let ok_choice = pb::DialogueChoice {
        topic_form: fr(1),
        topic_info_form: fr(2),
        prompt_text: "Ask about rumors".into(),
        said_before: false,
    };
    assert!(message(&pb::DialogueChoices {
        session_id: 1,
        npc_ref: fr(0x13483),
        choices: vec![ok_choice.clone(); MAX_DIALOGUE_CHOICES + 1],
    }.into()).is_err());
    assert!(message(&pb::DialogueChoices {
        session_id: 1,
        npc_ref: fr(0x13483),
        choices: vec![pb::DialogueChoice {
            prompt_text: "p".repeat(MAX_DIALOGUE_PROMPT + 1),
            ..ok_choice.clone()
        }],
    }.into()).is_err());
    assert!(message(&pb::DialogueChoices {
        session_id: 1,
        npc_ref: fr(0x13483),
        choices: vec![pb::DialogueChoice {
            prompt_text: "bad\tchoice".into(),
            ..ok_choice
        }],
    }.into()).is_err());

    // DialogueChoicePicked: prompt_text > 160
    assert!(message(&pb::DialogueChoicePicked {
        session_id: 1,
        speaker_player_id: 1,
        topic_form: fr(1),
        topic_info_form: fr(2),
        prompt_text: "q".repeat(MAX_DIALOGUE_PROMPT + 1),
    }.into()).is_err());
}

#[test]
fn equipment_appearance_anim_event_and_spell_cast_validation_bounds() {
    use coop_proto::validate::{
        message, MAX_ANIM_EVENT_ID, MAX_APPEARANCE_NAME, MAX_ARMOR_SLOTS, MAX_FACEGEN,
        MAX_HEAD_PARTS, MAX_TINT_COLORS,
    };
    let fr = |f| pb::FormRef { form_id: f, plugin_index: 0 };

    // Equipment armor slots <= 32
    assert!(message(&pb::Equipment {
        player_id: 1,
        armor: vec![fr(0x12e46); MAX_ARMOR_SLOTS],
        ..Default::default()
    }.into()).is_ok());
    assert!(message(&pb::Equipment {
        player_id: 1,
        armor: vec![fr(0x12e46); MAX_ARMOR_SLOTS + 1],
        ..Default::default()
    }.into()).is_err());

    // CharacterAppearance bounds: facegen <= 2048, tint_colors <= 64, head_parts <= 16, name <= 64, finite floats
    let ok_app = pb::CharacterAppearance {
        race: Some(fr(0x13746)),
        female: true,
        weight: 65.0,
        height: 1.02,
        facegen_morphs: vec![0xab; MAX_FACEGEN],
        tint_colors: vec![0xff112233; MAX_TINT_COLORS],
        hair: Some(fr(0x51618)),
        eyes: Some(fr(0x51509)),
        name: "A".repeat(MAX_APPEARANCE_NAME),
        blob_version: 1,
        player_id: 1,
        head_parts: vec![fr(0x51618); MAX_HEAD_PARTS],
        hair_color: 0xff332211,
        skin_color: 0xffe8c8a8,
    };
    assert!(message(&ok_app.clone().into()).is_ok());
    assert!(message(&pb::CharacterAppearance {
        facegen_morphs: vec![0; MAX_FACEGEN + 1],
        ..ok_app.clone()
    }.into()).is_err());
    assert!(message(&pb::CharacterAppearance {
        tint_colors: vec![0; MAX_TINT_COLORS + 1],
        ..ok_app.clone()
    }.into()).is_err());
    assert!(message(&pb::CharacterAppearance {
        head_parts: vec![fr(1); MAX_HEAD_PARTS + 1],
        ..ok_app.clone()
    }.into()).is_err());
    assert!(message(&pb::CharacterAppearance {
        name: "B".repeat(MAX_APPEARANCE_NAME + 1),
        ..ok_app.clone()
    }.into()).is_err());
    assert!(message(&pb::CharacterAppearance {
        name: "Bad\nName".into(),
        ..ok_app.clone()
    }.into()).is_err());
    assert!(message(&pb::CharacterAppearance {
        weight: f32::NAN,
        ..ok_app.clone()
    }.into()).is_err());
    assert!(message(&pb::CharacterAppearance {
        height: f32::INFINITY,
        ..ok_app
    }.into()).is_err());

    // AnimEvent event_id <= 1024
    assert!(message(&pb::AnimEvent {
        player_id: 1,
        event_id: MAX_ANIM_EVENT_ID,
        flags: 0x7,
        form_id: 0x12eb7,
        tick: 99,
    }.into()).is_ok());
    assert!(message(&pb::AnimEvent {
        player_id: 1,
        event_id: MAX_ANIM_EVENT_ID + 1,
        flags: 0,
        form_id: 0,
        tick: 99,
    }.into()).is_err());

    // SpellCast hand <= 3, phase <= 2, finite bounded target_pos
    assert!(message(&pb::SpellCast {
        caster: 1,
        spell: Some(fr(0x12fcd)),
        hand: 3,
        phase: 2,
        target_pos: Some(pb::Vec3 { x: 10.0, y: -20.0, z: 30.0 }),
        target: 0,
        tick: 5,
    }.into()).is_ok());
    assert!(message(&pb::SpellCast {
        caster: 1,
        spell: Some(fr(0x12fcd)),
        hand: 4,
        phase: 0,
        target_pos: None,
        target: 0,
        tick: 5,
    }.into()).is_err());
    assert!(message(&pb::SpellCast {
        caster: 1,
        spell: Some(fr(0x12fcd)),
        hand: 1,
        phase: 3,
        target_pos: None,
        target: 0,
        tick: 5,
    }.into()).is_err());
}
