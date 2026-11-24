//! Canonical quest state shared by the server cache and clients.
//!
//! `to_snapshot()` is deterministic (quests sorted by (plugin_index, form_id), stages and
//! objectives ascending), so a rejoin snapshot can be compared byte-for-byte.

use crate::pb::{FormRef, ObjectiveState, QuestEntry, QuestSnapshot};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct QuestModel {
    quests: BTreeMap<(u32, u32), (BTreeSet<u32>, BTreeMap<u32, u32>)>,
}

fn key(q: &Option<FormRef>) -> (u32, u32) {
    q.as_ref().map(|f| (f.plugin_index, f.form_id)).unwrap_or((0, 0))
}

impl QuestModel {
    pub fn apply_stage(&mut self, quest: &Option<FormRef>, stage: u32) {
        self.quests.entry(key(quest)).or_default().0.insert(stage);
    }
    pub fn apply_objective(&mut self, quest: &Option<FormRef>, objective: u32, state: u32) {
        self.quests.entry(key(quest)).or_default().1.insert(objective, state);
    }
    pub fn apply_snapshot(&mut self, s: &QuestSnapshot) {
        self.quests.clear();
        for q in &s.quests {
            let e = self.quests.entry(key(&q.quest)).or_default();
            e.0.extend(q.done_stages.iter().copied());
            for o in &q.objectives {
                e.1.insert(o.objective, o.state);
            }
        }
    }
    pub fn to_snapshot(&self) -> QuestSnapshot {
        QuestSnapshot {
            quests: self
                .quests
                .iter()
                .map(|(&(m, f), (stages, objs))| QuestEntry {
                    quest: Some(FormRef { form_id: f, plugin_index: m }),
                    done_stages: stages.iter().copied().collect(),
                    objectives: objs.iter().map(|(&objective, &state)| ObjectiveState { objective, state }).collect(),
                })
                .collect(),
        }
    }
    pub fn max_stage(&self, quest: &Option<FormRef>) -> Option<u32> {
        self.quests.get(&key(quest)).and_then(|e| e.0.iter().next_back().copied())
    }
    pub fn len(&self) -> usize {
        self.quests.len()
    }
    pub fn is_empty(&self) -> bool {
        self.quests.is_empty()
    }
}
