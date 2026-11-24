//! Shared NPC dialogue lock table & BG3-style co-op dialogue sessions ("Zuhören" / eavesdrop,
//! subtitle/voice mirroring, and listener choice voting).
//!
//! Mirrors `containers.rs` (COOP-PLAN §2.2b): prevents concurrent dialogue races on the same NPC,
//! gates mirrored `DialogueTopic` / `DialogueLine` / `DialogueChoices` / `DialogueChoicePicked`
//! to the active speaker, enrolls nearby or click-to-listen peers with immediate catch-up state,
//! and auto-releases locks + ends sessions on disconnect or idle expiry (default 120 s).

use coop_proto::msg::Msg;
use coop_proto::pb;
use coop_proto::validate::MAX_DIALOGUE_LISTENERS;
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::time::{Duration, Instant};

pub type Key = (u32, u32); // (plugin_index, form_id)

/// Auto-listen proximity threshold (~20 m in Skyrim world units).
pub const BG3_AUTO_LISTEN_RADIUS_UNITS: f64 = 1400.0;

fn form_key(f: &Option<pb::FormRef>) -> Key {
    f.as_ref().map(|x| (x.plugin_index, x.form_id)).unwrap_or((0, 0))
}

#[derive(Clone, Debug, PartialEq)]
pub struct DialogueSession {
    pub session_id: u64,
    pub npc_key: Key,
    pub npc_ref: Option<pb::FormRef>,
    pub speaker_player_id: u32,
    pub npc_name: String,
    pub listeners: BTreeSet<u32>,
    pub last_line: Option<pb::DialogueLine>,
    pub active_choices: Vec<pb::DialogueChoice>,
    pub votes: BTreeMap<u32, (pb::FormRef, pb::FormRef)>,
    pub auto_listen_nearby: bool,
    /// True once the speaker explicitly sent `DialogueSessionStart` (vs silent auto-create on lock).
    pub bg3_started: bool,
}

impl DialogueSession {
    pub fn start_msg(&self) -> pb::DialogueSessionStart {
        pb::DialogueSessionStart {
            session_id: self.session_id,
            npc_ref: self.npc_ref,
            speaker_player_id: self.speaker_player_id,
            npc_name: self.npc_name.clone(),
            listener_player_ids: self.listeners.iter().copied().collect(),
            auto_listen_nearby: self.auto_listen_nearby,
        }
    }

    pub fn end_msg(&self) -> pb::DialogueSessionEnd {
        pb::DialogueSessionEnd {
            session_id: self.session_id,
            npc_ref: self.npc_ref,
            speaker_player_id: self.speaker_player_id,
        }
    }

    /// Build ordered catch-up messages for a newly enrolled listener:
    /// `DialogueSessionStart`, latest `DialogueLine` (if any), `DialogueChoices` (if non-empty),
    /// and all current `DialogueVote`s.
    pub fn catchup_msgs(&self) -> Vec<Msg> {
        let mut out = Vec::with_capacity(2 + self.votes.len());
        out.push(self.start_msg().into());
        if let Some(line) = &self.last_line {
            out.push(line.clone().into());
        }
        if !self.active_choices.is_empty() {
            out.push(
                pb::DialogueChoices {
                    session_id: self.session_id,
                    npc_ref: self.npc_ref,
                    choices: self.active_choices.clone(),
                }
                .into(),
            );
        }
        for (&voter_pid, &(topic_form, topic_info_form)) in &self.votes {
            out.push(
                pb::DialogueVote {
                    session_id: self.session_id,
                    voter_player_id: voter_pid,
                    topic_form: Some(topic_form),
                    topic_info_form: Some(topic_info_form),
                }
                .into(),
            );
        }
        out
    }

    /// Returns `true` if `active_choices` is empty or the vote matches one of the active choices.
    pub fn validate_vote(
        &self,
        topic_form: &Option<pb::FormRef>,
        topic_info_form: &Option<pb::FormRef>,
    ) -> bool {
        if self.active_choices.is_empty() {
            return true;
        }
        let want_t = form_key(topic_form);
        let want_ti = form_key(topic_info_form);
        self.active_choices
            .iter()
            .any(|c| form_key(&c.topic_form) == want_t && form_key(&c.topic_info_form) == want_ti)
    }

    pub fn summary_json(&self) -> serde_json::Value {
        serde_json::json!({
            "session_id": self.session_id,
            "npc_form_id": self.npc_key.1,
            "npc_plugin_index": self.npc_key.0,
            "npc_name": self.npc_name,
            "speaker_player_id": self.speaker_player_id,
            "listeners": self.listeners.iter().copied().collect::<Vec<_>>(),
            "active_choices_count": self.active_choices.len(),
            "votes_count": self.votes.len(),
        })
    }
}

pub struct DialogueLockTable {
    map: HashMap<Key, (u32, Instant)>,
    next_session_id: u64,
    sessions_by_npc: HashMap<Key, DialogueSession>,
    npc_by_session: HashMap<u64, Key>,
}

impl Default for DialogueLockTable {
    fn default() -> Self {
        Self {
            map: HashMap::new(),
            next_session_id: 1,
            sessions_by_npc: HashMap::new(),
            npc_by_session: HashMap::new(),
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
pub enum LockOutcome {
    Granted,
    HeldBy(u32),
}

impl DialogueLockTable {
    pub fn acquire(&mut self, k: Key, who: u32, now: Instant, idle: Duration) -> LockOutcome {
        match self.map.get(&k) {
            Some(&(h, t)) if h != who && now.saturating_duration_since(t) < idle => {
                LockOutcome::HeldBy(h)
            }
            _ => {
                // If an expired lock from a different speaker existed, clear its stale session.
                if let Some(prev) = self.sessions_by_npc.get(&k) {
                    if prev.speaker_player_id != who {
                        let sid = prev.session_id;
                        self.sessions_by_npc.remove(&k);
                        self.npc_by_session.remove(&sid);
                    }
                }
                self.map.insert(k, (who, now));
                LockOutcome::Granted
            }
        }
    }

    /// Refresh timestamp and return `true` iff `who` is the active non-expired holder of `k`.
    pub fn touch(&mut self, k: Key, who: u32, now: Instant, idle: Duration) -> bool {
        match self.map.get_mut(&k) {
            Some((h, t)) if *h == who && now.saturating_duration_since(*t) < idle => {
                *t = now;
                true
            }
            _ => false,
        }
    }

    pub fn release(&mut self, k: Key, who: u32) -> bool {
        self.release_with_session(k, who).0
    }

    pub fn release_with_session(&mut self, k: Key, who: u32) -> (bool, Option<DialogueSession>) {
        if self.map.get(&k).map(|e| e.0) == Some(who) {
            self.map.remove(&k);
            let sess = self.remove_session_by_npc(k);
            (true, sess)
        } else {
            (false, None)
        }
    }

    pub fn holder(&self, k: Key) -> Option<u32> {
        self.map.get(&k).map(|e| e.0)
    }

    /// Remove all dialogue locks held by `who` (disconnect). Returns released keys.
    pub fn release_all(&mut self, who: u32) -> Vec<Key> {
        self.release_all_with_sessions(who)
            .into_iter()
            .map(|(k, _)| k)
            .collect()
    }

    pub fn release_all_with_sessions(&mut self, who: u32) -> Vec<(Key, Option<DialogueSession>)> {
        let mut ks: Vec<Key> = self
            .map
            .iter()
            .filter(|(_, v)| v.0 == who)
            .map(|(k, _)| *k)
            .collect();
        ks.sort_unstable();
        let mut out = Vec::with_capacity(ks.len());
        for k in ks {
            self.map.remove(&k);
            let sess = self.remove_session_by_npc(k);
            out.push((k, sess));
        }
        out
    }

    pub fn expire(&mut self, now: Instant, idle: Duration) -> Vec<(Key, u32)> {
        self.expire_with_sessions(now, idle)
            .into_iter()
            .map(|(k, who, _)| (k, who))
            .collect()
    }

    pub fn expire_with_sessions(
        &mut self,
        now: Instant,
        idle: Duration,
    ) -> Vec<(Key, u32, Option<DialogueSession>)> {
        let mut ks: Vec<(Key, u32)> = self
            .map
            .iter()
            .filter(|(_, v)| now.saturating_duration_since(v.1) >= idle)
            .map(|(k, v)| (*k, v.0))
            .collect();
        ks.sort_unstable();
        let mut out = Vec::with_capacity(ks.len());
        for (k, who) in ks {
            self.map.remove(&k);
            let sess = self.remove_session_by_npc(k);
            out.push((k, who, sess));
        }
        out
    }

    // ------------------------------------------------------------------ BG3 sessions

    fn remove_session_by_npc(&mut self, k: Key) -> Option<DialogueSession> {
        let sess = self.sessions_by_npc.remove(&k)?;
        self.npc_by_session.remove(&sess.session_id);
        Some(sess)
    }

    /// Ensure a BG3 session exists for `(k, speaker)` and return a mutable reference.
    /// Reuses the existing `session_id` if `(k, speaker)` already has an active session.
    pub fn ensure_session(
        &mut self,
        k: Key,
        npc_ref: Option<pb::FormRef>,
        speaker: u32,
        npc_name: Option<String>,
        auto_listen_nearby: Option<bool>,
    ) -> &mut DialogueSession {
        let reuse = self
            .sessions_by_npc
            .get(&k)
            .map(|s| s.speaker_player_id == speaker)
            .unwrap_or(false);
        if reuse {
            let s = self.sessions_by_npc.get_mut(&k).unwrap();
            if npc_ref.is_some() {
                s.npc_ref = npc_ref;
            }
            if let Some(name) = npc_name {
                if !name.is_empty() {
                    s.npc_name = name;
                }
            }
            if let Some(auto) = auto_listen_nearby {
                s.auto_listen_nearby = auto;
            }
            return s;
        }
        let _ = self.remove_session_by_npc(k);
        let sid = self.next_session_id;
        self.next_session_id = self.next_session_id.saturating_add(1).max(1);
        let canonical_ref = npc_ref.or(Some(pb::FormRef {
            plugin_index: k.0,
            form_id: k.1,
        }));
        let sess = DialogueSession {
            session_id: sid,
            npc_key: k,
            npc_ref: canonical_ref,
            speaker_player_id: speaker,
            npc_name: npc_name.unwrap_or_default(),
            listeners: BTreeSet::new(),
            last_line: None,
            active_choices: Vec::new(),
            votes: BTreeMap::new(),
            auto_listen_nearby: auto_listen_nearby.unwrap_or(false),
            bg3_started: false,
        };
        self.npc_by_session.insert(sid, k);
        self.sessions_by_npc.insert(k, sess);
        self.sessions_by_npc.get_mut(&k).unwrap()
    }

    pub fn resolve_session_id(&self, session_id: u64, npc_ref: &Option<pb::FormRef>) -> Option<u64> {
        if session_id != 0 {
            if self.npc_by_session.contains_key(&session_id) {
                return Some(session_id);
            }
            return None;
        }
        if npc_ref.is_some() {
            return self.sessions_by_npc.get(&form_key(npc_ref)).map(|s| s.session_id);
        }
        None
    }

    pub fn session_by_id(&self, session_id: u64) -> Option<&DialogueSession> {
        let k = self.npc_by_session.get(&session_id)?;
        self.sessions_by_npc.get(k)
    }

    pub fn session_by_id_mut(&mut self, session_id: u64) -> Option<&mut DialogueSession> {
        let k = *self.npc_by_session.get(&session_id)?;
        self.sessions_by_npc.get_mut(&k)
    }

    pub fn session_by_npc(&self, k: Key) -> Option<&DialogueSession> {
        self.sessions_by_npc.get(&k)
    }

    pub fn enroll_listener(&mut self, session_id: u64, pid: u32) -> Result<bool, &'static str> {
        let Some(sess) = self.session_by_id_mut(session_id) else {
            return Err("no active dialogue session");
        };
        if pid == sess.speaker_player_id {
            return Err("speaker cannot be a listener");
        }
        if sess.listeners.contains(&pid) {
            return Ok(false);
        }
        if sess.listeners.len() >= MAX_DIALOGUE_LISTENERS {
            return Err("dialogue listener limit reached");
        }
        sess.listeners.insert(pid);
        Ok(true)
    }

    pub fn remove_listener(&mut self, session_id: u64, pid: u32) -> bool {
        let Some(sess) = self.session_by_id_mut(session_id) else {
            return false;
        };
        sess.votes.remove(&pid);
        sess.listeners.remove(&pid)
    }

    /// Remove `pid` from every active session where they were listening (on disconnect).
    /// Returns `(session_id, npc_ref, speaker_player_id, remaining_listeners)` for each updated session.
    pub fn remove_listener_from_all(
        &mut self,
        pid: u32,
    ) -> Vec<(u64, Option<pb::FormRef>, u32, Vec<u32>)> {
        let mut out = Vec::new();
        for sess in self.sessions_by_npc.values_mut() {
            if sess.listeners.remove(&pid) {
                sess.votes.remove(&pid);
                out.push((
                    sess.session_id,
                    sess.npc_ref,
                    sess.speaker_player_id,
                    sess.listeners.iter().copied().collect(),
                ));
            }
        }
        out.sort_unstable_by_key(|e| e.0);
        out
    }

    /// End a session explicitly and release its NPC lock if held by its speaker.
    pub fn end_session(&mut self, session_id: u64) -> Option<DialogueSession> {
        let k = self.npc_by_session.remove(&session_id)?;
        let sess = self.sessions_by_npc.remove(&k)?;
        if self.map.get(&k).map(|e| e.0) == Some(sess.speaker_player_id) {
            self.map.remove(&k);
        }
        Some(sess)
    }

    pub fn active_session_count(&self) -> usize {
        self.sessions_by_npc.len()
    }

    pub fn sessions_summary(&self) -> Vec<serde_json::Value> {
        let mut list: Vec<&DialogueSession> = self.sessions_by_npc.values().collect();
        list.sort_unstable_by_key(|s| s.session_id);
        list.into_iter().map(|s| s.summary_json()).collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn contention_touch_release_disconnect_and_expiry() {
        let mut t = DialogueLockTable::default();
        let now = Instant::now();
        let idle = Duration::from_secs(120);
        let npc = (0, 0x13478);

        assert_eq!(t.acquire(npc, 1, now, idle), LockOutcome::Granted);
        assert_eq!(t.acquire(npc, 2, now, idle), LockOutcome::HeldBy(1));
        assert!(t.touch(npc, 1, now + Duration::from_secs(60), idle));
        assert!(!t.touch(npc, 2, now + Duration::from_secs(60), idle));
        assert!(!t.release(npc, 2));

        // Touch refreshed deadline to now + 60s, so now + 120s is NOT expired yet.
        assert!(t.expire(now + Duration::from_secs(120), idle).is_empty());
        assert_eq!(t.holder(npc), Some(1));

        // Disconnect releases all locks held by player 1.
        assert_eq!(t.release_all(1), vec![npc]);
        assert_eq!(t.holder(npc), None);

        // Now player 2 can acquire and eventually expires after 120 s idle.
        assert_eq!(t.acquire(npc, 2, now + Duration::from_secs(121), idle), LockOutcome::Granted);
        assert_eq!(
            t.expire(now + Duration::from_secs(241), idle),
            vec![(npc, 2)]
        );
        assert_eq!(t.holder(npc), None);
    }

    #[test]
    fn bg3_session_lifecycle_monotonic_ids_listeners_votes_and_cleanup() {
        let mut t = DialogueLockTable::default();
        let now = Instant::now();
        let idle = Duration::from_secs(120);
        let npc = (0, 0x13483);
        let npc_ref = Some(pb::FormRef { plugin_index: 0, form_id: 0x13483 });

        assert_eq!(t.acquire(npc, 1, now, idle), LockOutcome::Granted);
        let sid1 = t
            .ensure_session(npc, npc_ref, 1, Some("Orgnar".into()), Some(true))
            .session_id;
        assert_eq!(sid1, 1);
        // Re-ensuring for same speaker reuses session_id.
        assert_eq!(
            t.ensure_session(npc, npc_ref, 1, Some("Orgnar".into()), Some(true))
                .session_id,
            sid1
        );

        assert_eq!(t.enroll_listener(sid1, 2), Ok(true));
        assert_eq!(t.enroll_listener(sid1, 2), Ok(false));
        assert!(t.enroll_listener(sid1, 1).is_err());

        // Choices & vote validation.
        let tf1 = pb::FormRef { form_id: 0x100, plugin_index: 0 };
        let ti1 = pb::FormRef { form_id: 0x200, plugin_index: 0 };
        let sess = t.session_by_id_mut(sid1).unwrap();
        sess.active_choices = vec![pb::DialogueChoice {
            topic_form: Some(tf1),
            topic_info_form: Some(ti1),
            prompt_text: "Ale please".into(),
            said_before: false,
        }];
        assert!(sess.validate_vote(&Some(tf1), &Some(ti1)));
        assert!(!sess.validate_vote(&Some(pb::FormRef { form_id: 0x999, plugin_index: 0 }), &Some(ti1)));
        sess.votes.insert(2, (tf1, ti1));
        assert_eq!(sess.catchup_msgs().len(), 3); // start + choices + 1 vote

        // Listener disconnect removes listener & their vote.
        let removed = t.remove_listener_from_all(2);
        assert_eq!(removed.len(), 1);
        assert!(t.session_by_id(sid1).unwrap().listeners.is_empty());
        assert!(t.session_by_id(sid1).unwrap().votes.is_empty());

        // Ending session frees lock; next session gets monotonic session_id = 2.
        let ended = t.end_session(sid1).unwrap();
        assert_eq!(ended.session_id, 1);
        assert_eq!(t.holder(npc), None);
        assert_eq!(t.active_session_count(), 0);

        assert_eq!(t.acquire(npc, 2, now, idle), LockOutcome::Granted);
        let sid2 = t
            .ensure_session(npc, npc_ref, 2, Some("Orgnar".into()), Some(false))
            .session_id;
        assert_eq!(sid2, 2);
    }

    proptest::proptest! {
        #[test]
        fn never_two_dialogue_holders(ops in proptest::collection::vec((0u8..4, 1u32..5, 0u32..3), 0..200)) {
            let mut l = DialogueLockTable::default();
            let now = Instant::now();
            let idle = Duration::from_secs(120);
            for (op, who, npc) in ops {
                let k = (0, npc);
                let before = l.holder(k);
                match op {
                    0 => {
                        let r = l.acquire(k, who, now, idle);
                        if let Some(h) = before {
                            if h != who {
                                proptest::prop_assert_eq!(r, LockOutcome::HeldBy(h));
                            }
                        }
                    }
                    1 => {
                        let ok = l.touch(k, who, now, idle);
                        proptest::prop_assert_eq!(ok, before == Some(who));
                    }
                    2 => { l.release(k, who); }
                    _ => { l.release_all(who); }
                }
            }
        }
    }
}
