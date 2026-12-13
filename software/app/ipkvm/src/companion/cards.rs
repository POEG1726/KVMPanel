//! Companion data shown by the board's local Dashboard.

use crate::{json, validate, ApiError, Value};
use std::time::{Duration, Instant};

const QUOTA_TTL: Duration = Duration::from_secs(75);
const ACTIVE_TTL: Duration = Duration::from_secs(6);
const MEDIA_TTL: Duration = Duration::from_secs(12);

#[derive(Default)]
struct Sample {
    value: Value,
    at: Option<Instant>,
}

impl Sample {
    fn current(&self, now: Instant, ttl: Duration) -> Value {
        if self
            .at
            .is_some_and(|at| now.saturating_duration_since(at) < ttl)
        {
            self.value.clone()
        } else {
            Value::Null
        }
    }

    fn update(&mut self, value: &Value, now: Instant) {
        self.value = value.clone();
        self.at = Some(now);
    }
}

struct PendingAction {
    id: u32,
    name: String,
    at: Instant,
}

impl PendingAction {
    fn active(&self, now: Instant) -> bool {
        now.saturating_duration_since(self.at) < ACTIVE_TTL
    }
}

#[derive(Default)]
pub(super) struct Cards {
    quotas: Sample,
    applications: Sample,
    media: Sample,
    llm: Sample,
    hardware: Sample,
    action: Option<PendingAction>,
    llm_action: Option<PendingAction>,
    next_id: u32,
}

impl Cards {
    pub(super) fn snapshot(&self, now: Instant) -> Value {
        json!({
            "t":"companion",
            "quotas":self.quotas.current(now, QUOTA_TTL),
            "applications":self.applications.current(now, ACTIVE_TTL),
            "media":self.media.current(now, MEDIA_TTL),
            "llm":self.llm.current(now, ACTIVE_TTL),
            "hardware":self.hardware.current(now, QUOTA_TTL)
        })
    }

    pub(super) fn publish(&mut self, request: &Value, now: Instant) -> Result<Value, ApiError> {
        let data = request["data"]
            .as_object()
            .filter(|fields| {
                fields.keys().all(|key| {
                    matches!(
                        key.as_str(),
                        "quotas" | "applications" | "media" | "llm" | "hardware"
                    )
                })
            })
            .ok_or_else(|| ApiError::new(400, "invalid_dashboard_data"))?;
        let mut next = self.snapshot(now);
        for (key, value) in data {
            if key == "media"
                && value.is_object()
                && value["id"] == self.media.value["id"]
                && value.get("cover").is_none()
                && self.media.value.get("cover").is_some()
            {
                let cover = self.media.value["cover"].clone();
                next["media"] = value.clone();
                next["media"]["cover"] = cover;
            } else {
                next[key] = value.clone();
            }
        }
        validate("ToPanel", &next)?;
        for key in data.keys() {
            match key.as_str() {
                "quotas" => self.quotas.update(&next[key], now),
                "applications" => self.applications.update(&next[key], now),
                "media" => self.media.update(&next[key], now),
                "llm" => self.llm.update(&next[key], now),
                "hardware" => self.hardware.update(&next[key], now),
                _ => unreachable!(),
            }
        }
        for (slot, ack) in [
            (&mut self.action, "media_ack"),
            (&mut self.llm_action, "llm_ack"),
        ] {
            if slot
                .as_ref()
                .is_some_and(|action| request[ack] == action.id || !action.active(now))
            {
                *slot = None;
            }
        }
        let mut reply = json!({});
        if let Some(action) = &self.action {
            reply["media_action"] = action.name.clone().into();
            reply["media_action_id"] = action.id.into();
        }
        if let Some(action) = &self.llm_action {
            reply["llm_action"] = action.name.clone().into();
            reply["llm_action_id"] = action.id.into();
        }
        Ok(reply)
    }

    fn next_action(&mut self, name: &str, now: Instant) -> PendingAction {
        self.next_id = self.next_id.wrapping_add(1).max(1);
        PendingAction {
            id: self.next_id,
            name: name.to_owned(),
            at: now,
        }
    }

    /// Queue "start" (Basalt offline and the PC can start it) or "load" (Basalt up without a model).
    pub(super) fn queue_llm(&mut self, name: &str, now: Instant) -> Result<(), ApiError> {
        let llm = self.llm.current(now, ACTIVE_TTL);
        let allowed = match name {
            "start" => llm["state"] == "offline" && llm["can_start"] == true,
            "load" => llm["state"] == "unloaded",
            _ => false,
        };
        if !allowed {
            return Err(ApiError::new(409, "llm_action_unavailable"));
        }
        if self.llm_action.as_ref().is_some_and(|a| a.active(now)) {
            return Err(ApiError::new(409, "llm_command_pending"));
        }
        self.llm_action = Some(self.next_action(name, now));
        Ok(())
    }

    pub(super) fn queue_media(&mut self, name: &str, now: Instant) -> Result<(), ApiError> {
        if self.media.current(now, MEDIA_TTL).is_null() {
            return Err(ApiError::new(409, "no_active_media"));
        }
        if self
            .action
            .as_ref()
            .is_some_and(|action| action.active(now))
        {
            return Err(ApiError::new(409, "media_command_pending"));
        }
        self.action = Some(self.next_action(name, now));
        Ok(())
    }

    pub(super) fn clear(&mut self) {
        *self = Self {
            next_id: self.next_id,
            ..Self::default()
        };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hardware_is_kept_with_the_quota_lifetime() {
        let now = Instant::now();
        let mut cards = Cards::default();
        assert!(cards.snapshot(now)["hardware"].is_null());
        let hardware = json!({"cpu":"Ryzen 9 9950X3D","gpu":"RTX 5090","memory":"DDR5-6000 2×32G",
            "board":"B850M AORUS ELITE ICE","disks":["SSD 2T","990 EVO 4T"]});
        cards
            .publish(&json!({"data":{"hardware":hardware}}), now)
            .unwrap();
        let later = now + ACTIVE_TTL;
        assert_eq!(cards.snapshot(later)["hardware"], hardware);
        assert!(cards.snapshot(now + QUOTA_TTL)["hardware"].is_null());
        let bad = json!({"data":{"hardware":{"cpu":"x"}}});
        assert!(cards.publish(&bad, now).is_err());
    }

    #[test]
    fn partial_samples_keep_same_track_cover_and_expire_independently() {
        let now = Instant::now();
        let mut cards = Cards::default();
        let media = json!({"id":"track","title":"Song","artist":"","source":"app",
            "playing":true,"position_s":0,"duration_s":60,"cover":"YQ=="});
        let quotas = json!([{"provider":"codex","label":"5 h","used_percent":0,
            "reset_at":1730000000,"observed_at":1730000000}]);
        cards
            .publish(&json!({"data":{"media":media,"quotas":quotas}}), now)
            .unwrap();
        cards.queue_media("next", now).unwrap();
        let mut later_media = media.clone();
        later_media.as_object_mut().unwrap().remove("cover");
        later_media["position_s"] = 1.into();
        let later = now + Duration::from_secs(1);
        let pending = cards
            .publish(&json!({"data":{"media":later_media}}), later)
            .unwrap();
        assert_eq!(pending["media_action"], "next");
        assert_eq!(cards.snapshot(later)["media"]["cover"], "YQ==");
        let repeated = cards.publish(&json!({"data":{}}), later).unwrap();
        assert_eq!(repeated, pending);
        let cleared = cards
            .publish(
                &json!({"data":{},"media_ack":pending["media_action_id"]}),
                later,
            )
            .unwrap();
        assert_eq!(cleared, json!({}));
        assert!(cards
            .publish(&json!({"data":{"applications":[{"bad":true}]}}), later)
            .is_err());
        let expired = cards.snapshot(later + MEDIA_TTL);
        assert!(expired["media"].is_null());
        assert_eq!(expired["quotas"][0]["used_percent"], 0);
        cards
            .publish(&json!({"data":{"media":later_media}}), later + MEDIA_TTL)
            .unwrap();
        assert_eq!(cards.snapshot(later + MEDIA_TTL)["media"]["cover"], "YQ==");
    }

    #[test]
    fn local_llm_card_validates_and_expires_with_active_samples() {
        let now = Instant::now();
        let mut cards = Cards::default();
        let llm = json!({"state":"generating","model":"Qwen","load_percent":null,
            "decode_tok_s":128.7,"decode_live":true,"prefill_tok_s":1476,"prefill_live":false,
            "ttft_s":0.4,"slots_active":2,"slots_total":4,"queued":0,
            "context_tokens":1024,"context_max":262144,"decode_history":[1.5,0,3],"can_start":true,
            "load_s":null,"next_model":null,"phase":null,"best_decode_tok_s":null,"slots":[{"id":0,"state":"decoding","tok_s":128.7,"tok_s_live":true,"ctx_used":1024,"n_ctx":262144}],"experts":{"vram":72,"peer":10,"cpu":18,"ssd":null,"held":6000,"total":24576,"cells":"0261","heat":"0691"}});
        cards.publish(&json!({"data":{"llm":llm}}), now).unwrap();
        assert_eq!(cards.snapshot(now)["llm"]["decode_tok_s"], 128.7);
        let offline = json!({"state":"offline","model":null,"load_percent":null,
            "decode_tok_s":null,"decode_live":false,"prefill_tok_s":null,"prefill_live":false,
            "ttft_s":null,"slots_active":null,"slots_total":null,"queued":null,
            "context_tokens":null,"context_max":null,"decode_history":[],"can_start":true,
            "load_s":null,"next_model":null,"phase":null,"best_decode_tok_s":null,"slots":[],"experts":null});
        cards
            .publish(&json!({"data":{"llm":offline}}), now)
            .unwrap();
        assert_eq!(cards.snapshot(now)["llm"]["state"], "offline");
        let mut bad = llm.clone();
        bad["state"] = "Generating!".into();
        assert!(cards.publish(&json!({"data":{"llm":bad}}), now).is_err());
        assert_eq!(cards.snapshot(now)["llm"]["state"], "offline");
        assert!(cards.snapshot(now + ACTIVE_TTL)["llm"].is_null());
    }

    #[test]
    fn llm_start_is_queued_only_when_offline_and_cleared_by_ack() {
        let now = Instant::now();
        let mut cards = Cards::default();
        assert!(cards.queue_llm("start", now).is_err());
        let mut llm = json!({"state":"generating","model":"Qwen","load_percent":null,
            "decode_tok_s":1,"decode_live":true,"prefill_tok_s":null,"prefill_live":false,
            "ttft_s":null,"slots_active":1,"slots_total":4,"queued":0,
            "context_tokens":null,"context_max":null,"decode_history":[],"can_start":true,
            "load_s":null,"next_model":null,"phase":null,"best_decode_tok_s":null,"slots":[],"experts":null});
        cards.publish(&json!({"data":{"llm":llm}}), now).unwrap();
        assert!(cards.queue_llm("start", now).is_err());
        llm["state"] = "offline".into();
        llm["can_start"] = false.into();
        cards.publish(&json!({"data":{"llm":llm}}), now).unwrap();
        assert!(cards.queue_llm("start", now).is_err());
        llm["can_start"] = true.into();
        cards.publish(&json!({"data":{"llm":llm}}), now).unwrap();
        assert!(cards.queue_llm("load", now).is_err());
        cards.queue_llm("start", now).unwrap();
        assert_eq!(
            cards.queue_llm("start", now).unwrap_err().code,
            "llm_command_pending"
        );
        let pending = cards.publish(&json!({"data":{}}), now).unwrap();
        assert_eq!(pending["llm_action"], "start");
        assert!(pending.get("media_action").is_none());
        let cleared = cards
            .publish(&json!({"data":{},"llm_ack":pending["llm_action_id"]}), now)
            .unwrap();
        assert_eq!(cleared, json!({}));
        llm["state"] = "unloaded".into();
        cards.publish(&json!({"data":{"llm":llm}}), now).unwrap();
        cards.queue_llm("load", now).unwrap();
        let later = now + ACTIVE_TTL;
        assert_eq!(
            cards.publish(&json!({"data":{}}), later).unwrap(),
            json!({})
        );
    }
}
