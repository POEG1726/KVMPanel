//! PC-initiated transactions over the existing vendor HID reports.

mod cards;

use crate::{hardware::MicrophoneReport, json, ApiError, App, Value};
use std::{
    io,
    sync::Mutex,
    time::{Duration, Instant},
};
use tokio::sync::OwnedMutexGuard;

const PAYLOAD: usize = 44;
/// A dashboard.publish with a 256 px cover and 24 applications needs more room than a reply does.
const MAX_REQUEST: usize = 49_152;
const MAX_REPLY: usize = 16_384;
const MAX_PARTS: usize = MAX_REQUEST.div_ceil(PAYLOAD);
const IDLE: Duration = Duration::from_secs(2);
const DEADLINE: Duration = Duration::from_secs(12);

#[derive(Default)]
pub(crate) struct Companion {
    wire: Mutex<Wire>,
    cards: Mutex<cards::Cards>,
}

#[derive(Default)]
struct Wire {
    generation: u64,
    link: Option<Link>,
}

struct Link {
    _lease: OwnedMutexGuard<()>,
    seq: u16,
    total: usize,
    created: Instant,
    activity: Instant,
    stage: Stage,
}

enum Stage {
    Receive {
        next: usize,
        bytes: Vec<u8>,
    },
    Execute,
    Send {
        bytes: Vec<u8>,
        part: usize,
        sent: Instant,
        after_reply: Option<AfterReply>,
    },
}

enum AfterReply {
    ApplyUsb(String),
    StartUpdate { session: String, ticket: String },
}

impl Companion {
    pub(crate) fn snapshot(&self) -> Value {
        self.cards.lock().unwrap().snapshot(Instant::now())
    }

    pub(crate) fn media_control(&self, action: &str) -> Result<(), ApiError> {
        self.cards
            .lock()
            .unwrap()
            .queue_media(action, Instant::now())
    }

    pub(crate) fn llm_control(&self, action: &str) -> Result<(), ApiError> {
        self.cards.lock().unwrap().queue_llm(action, Instant::now())
    }

    pub(crate) fn reset_cards(&self) {
        self.cards.lock().unwrap().clear();
    }

    pub(crate) fn expire(&self, app: &App) {
        let now = Instant::now();
        let mut wire = self.wire.lock().unwrap();
        if let Some(link) = &mut wire.link {
            if (!matches!(link.stage, Stage::Execute) && now.duration_since(link.activity) >= IDLE)
                || now.duration_since(link.created) >= DEADLINE
            {
                wire.link = None;
            } else if let Stage::Send { sent, .. } = &mut link.stage {
                if now.duration_since(*sent) >= Duration::from_millis(150) {
                    *sent = now;
                    response_part(app, link);
                }
            }
        }
    }

    /// Consume companion frames before handing legacy reports to the telemetry decoder.
    pub(crate) fn packet(&self, app: &App, raw: &[u8]) -> bool {
        let Some(body) = raw.strip_prefix(&[3]) else {
            return false;
        };
        let body = body.split(|b| *b == 0).next().unwrap();
        match body.first() {
            Some(b'>') => {
                if app.applied_usb()["companion"] == true {
                    self.receive(app, &body[1..]);
                }
                true
            }
            Some(b'@') => {
                self.acknowledge(app, &body[1..]);
                true
            }
            _ => false,
        }
    }

    fn receive(&self, app: &App, body: &[u8]) {
        let Some((seq, part, total, data)) = fragment(body) else {
            return;
        };
        let now = Instant::now();
        let mut wire = self.wire.lock().unwrap();
        if wire.link.is_none() {
            if part != 1 {
                return;
            }
            let Some(lease) = app.mcp.host.reserve_wire() else {
                return;
            };
            wire.generation = wire.generation.wrapping_add(1);
            wire.link = Some(Link {
                _lease: lease,
                seq,
                total,
                created: now,
                activity: now,
                stage: Stage::Receive {
                    next: 1,
                    bytes: Vec::new(),
                },
            });
        }
        let generation = wire.generation;
        let link = wire.link.as_mut().unwrap();
        if link.seq != seq || link.total != total {
            return;
        }
        let Stage::Receive { next, bytes } = &mut link.stage else {
            if part == total {
                request_ack(app, seq, part);
                response_part(app, link);
            }
            return;
        };
        if part + 1 == *next {
            request_ack(app, seq, part);
            return;
        }
        if part != *next || bytes.len() + data.len() > MAX_REQUEST {
            return;
        }
        link.activity = now;
        bytes.extend_from_slice(data);
        *next += 1;
        request_ack(app, seq, part);
        if part == total {
            let request = std::mem::replace(&mut link.stage, Stage::Execute);
            let Stage::Receive { bytes, .. } = request else {
                unreachable!()
            };
            let app = app.clone();
            tokio::spawn(async move {
                let (reply, after_reply) = execute(&app, &bytes).await;
                let bytes = encode_reply(reply);
                let mut wire = app.companion.wire.lock().unwrap();
                if wire.generation != generation {
                    return;
                }
                let Some(link) = wire.link.as_mut() else {
                    return;
                };
                let now = Instant::now();
                link.activity = now;
                link.stage = Stage::Send {
                    bytes,
                    part: 1,
                    sent: now,
                    after_reply,
                };
                response_part(&app, link);
            });
        }
    }

    fn acknowledge(&self, app: &App, body: &[u8]) {
        let Some((seq, part)) = std::str::from_utf8(body)
            .ok()
            .and_then(|s| s.split_once(':'))
            .and_then(|(seq, part)| Some((seq.parse::<u16>().ok()?, part.parse::<usize>().ok()?)))
        else {
            return;
        };
        let mut wire = self.wire.lock().unwrap();
        let Some(link) = wire.link.as_mut().filter(|link| link.seq == seq) else {
            return;
        };
        let Stage::Send {
            bytes,
            part: current,
            sent,
            after_reply,
        } = &mut link.stage
        else {
            return;
        };
        if *current != part {
            return;
        }
        if part == bytes.len().div_ceil(PAYLOAD) {
            let after_reply = after_reply.take();
            wire.link = None;
            if let Some(action) = after_reply {
                let app = app.clone();
                tokio::task::spawn_blocking(move || {
                    // The final reply is acknowledged before changing the USB device.
                    let result = match action {
                        AfterReply::ApplyUsb(session) => app
                            .require_usb(&session, "usb")
                            .and_then(|_| app.apply_companion_usb()),
                        AfterReply::StartUpdate { session, ticket } => app
                            .require_usb(&session, "updates")
                            .and_then(|_| app.start_update_usb(Some(&ticket))),
                    };
                    if let Err(error) = result {
                        eprintln!("kvmd: USB companion action failed: {}", error.code);
                    }
                });
            }
        } else {
            *current += 1;
            let now = Instant::now();
            *sent = now;
            link.activity = now;
            response_part(app, link);
        }
    }
}

fn write(app: &App, prefix: &str, payload: &[u8]) -> io::Result<()> {
    let mut report = [0; 64];
    report[0] = 4;
    let header = 1 + prefix.len();
    report[1..header].copy_from_slice(prefix.as_bytes());
    report[header..header + payload.len()].copy_from_slice(payload);
    app.hw.host_write(&report)
}

fn request_ack(app: &App, seq: u16, part: usize) {
    let _ = write(app, &format!("+{seq}:{part}"), &[]);
}

fn response_part(app: &App, link: &Link) {
    if let Stage::Send { bytes, part, .. } = &link.stage {
        let start = (part - 1) * PAYLOAD;
        let end = (start + PAYLOAD).min(bytes.len());
        let total = bytes.len().div_ceil(PAYLOAD);
        let _ = write(
            app,
            &format!("={}:{part}/{total}:", link.seq),
            &bytes[start..end],
        );
    }
}

fn fragment(body: &[u8]) -> Option<(u16, usize, usize, &[u8])> {
    let mut fields = body.splitn(3, |byte| *byte == b':');
    let seq = std::str::from_utf8(fields.next()?).ok()?.parse().ok()?;
    let (part, total) = std::str::from_utf8(fields.next()?).ok()?.split_once('/')?;
    let (part, total) = (part.parse::<usize>().ok()?, total.parse::<usize>().ok()?);
    let data = fields.next()?;
    (part > 0 && part <= total && total <= MAX_PARTS && !data.is_empty())
        .then_some((seq, part, total, data))
}

type Reply = Result<Value, ApiError>;

/// Replies stay within the 16 KiB the host and the MCP lane budget for, whatever a request carried.
fn encode_reply(reply: Reply) -> Vec<u8> {
    let reply = match reply {
        Ok(data) => json!({"ok":true,"data":data}),
        Err(err) => json!({"ok":false,"error":err.code,"detail":err.detail}),
    };
    let bytes = serde_json::to_vec(&reply).unwrap();
    if bytes.len() > MAX_REPLY {
        return b"{\"ok\":false,\"error\":\"reply_too_large\"}".to_vec();
    }
    bytes
}

async fn execute(app: &App, bytes: &[u8]) -> (Reply, Option<AfterReply>) {
    let v: Value = match serde_json::from_slice(bytes) {
        Ok(v) => v,
        Err(_) => return (Err(ApiError::new(400, "invalid_json")), None),
    };
    let token = v["token"].as_str().unwrap_or("");
    let mut after_reply = None;
    let reply = match v["method"].as_str() {
        Some("ping") => Ok(json!({"protocol":1})),
        Some("auth.login") => {
            app.usb_login(json!({"username":v["username"],"password":v["password"]}))
                .await
        }
        Some("auth.password") => {
            app.usb_password(token, json!({"old":v["old"],"new":v["new"]}))
                .await
        }
        Some("config.get") => app.require_usb(token, "").map(|_| config(app)),
        Some("dashboard.publish") => app
            .companion
            .cards
            .lock()
            .unwrap()
            .publish(&v, Instant::now()),
        Some("config.patch") => {
            let app = app.clone();
            let token = token.to_owned();
            tokio::task::spawn_blocking(move || patch(&app, &token, &v["patch"]))
                .await
                .unwrap_or_else(|_| Err(ApiError::new(500, "internal")))
        }
        Some("usb.apply") => app.require_usb(token, "usb").and_then(|_| {
            if app.config()["usb"]["companion"] != true {
                return Err(ApiError::new(409, "usb_companion_required"));
            }
            after_reply = Some(AfterReply::ApplyUsb(token.to_owned()));
            Ok(json!({"accepted":true}))
        }),
        Some("update.bulk") => app.require_usb(token, "updates").and_then(|_| {
            app.check_update_usb()?;
            let ticket = uuid::Uuid::new_v4().simple().to_string();
            after_reply = Some(AfterReply::StartUpdate {
                session: token.to_owned(),
                ticket: ticket.clone(),
            });
            Ok(json!({"accepted":true,"ticket":ticket}))
        }),
        _ => Err(ApiError::new(400, "unknown_method")),
    };
    (reply, after_reply)
}

/// Live HiFi4 report for the Windows companion. `raw_only` means the directional
/// processing is on but the firmware cannot do it, so the raw channel mix is sent.
/// The other fields are null until the first KVK1.
fn microphone_report(config: &Value, report: Option<MicrophoneReport>) -> Value {
    let directional = config["microphone"]["directional"] == true;
    json!({
        "raw_only": report.is_some_and(|r| !r.full) && directional,
        "effective_strength": report.map(|r| r.strength),
        "postfilter_supported": report.map(|r| r.gtcrn_supported()),
        "postfilter_active": report.map(|r| if r.gtcrn_active() { "gtcrn" } else { "wiener" }),
    })
}

fn config(app: &App) -> Value {
    let config = app.config();
    let budget = crate::usb_budget(&config["usb"]);
    let microphone = microphone_report(&config, app.hw.microphone_report());
    json!({"config":config,"applied_usb":app.applied_usb(),"microphone_report":microphone,"budget":budget})
}

fn patch(app: &App, token: &str, patch: &Value) -> Reply {
    let user = app.require_usb(token, "")?;
    let Some(fields) = patch.as_object() else {
        return Err(ApiError::new(400, "invalid_config"));
    };
    if fields.keys().any(|key| {
        !matches!(
            key.as_str(),
            "panel" | "function_key" | "usb" | "microphone" | "kvm"
        )
    }) {
        return Err(ApiError::new(400, "unsupported_config_section"));
    }
    if patch["usb"]["companion"] == false {
        return Err(ApiError::new(409, "usb_companion_required"));
    }
    app.patch_config(patch, Some(&user))?;
    Ok(config(app))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn input(app: &App, header: &str, payload: &[u8]) {
        let mut report = [0; 64];
        report[0] = 3;
        let offset = 1 + header.len();
        report[1..offset].copy_from_slice(header.as_bytes());
        report[offset..offset + payload.len()].copy_from_slice(payload);
        assert!(app.companion.packet(app, &report));
    }

    async fn exchange(app: &App, seq: u16, request: Value, finish: bool) -> (Value, usize) {
        let request = serde_json::to_vec(&request).unwrap();
        let count = request.len().div_ceil(PAYLOAD);
        for (index, chunk) in request.chunks(PAYLOAD).enumerate() {
            let part = index + 1;
            input(app, &format!(">{seq}:{part}/{count}:"), chunk);
        }
        assert!(app.mcp.host.reserve_wire().is_none());
        let (reply, total) = tokio::time::timeout(Duration::from_secs(3), async {
            loop {
                {
                    let wire = app.companion.wire.lock().unwrap();
                    if let Stage::Send { bytes, .. } = &wire.link.as_ref().unwrap().stage {
                        break (
                            serde_json::from_slice(bytes).unwrap(),
                            bytes.len().div_ceil(PAYLOAD),
                        );
                    }
                }
                tokio::time::sleep(Duration::from_millis(2)).await;
            }
        })
        .await
        .unwrap();
        let acknowledgements = if finish { total } else { total - 1 };
        for part in 1..=acknowledgements {
            input(app, &format!("@{seq}:{part}"), &[]);
        }
        (reply, total)
    }

    #[tokio::test]
    async fn config_is_authenticated_and_apply_waits_for_the_last_ack() {
        let dir = tempfile::tempdir().unwrap();
        let app = App::new(dir.path(), true).unwrap();
        let (denied, _) = exchange(&app, 1, json!({"method":"config.get"}), true).await;
        assert_eq!(denied["error"], "unauthenticated");
        let (auth, _) = exchange(
            &app,
            2,
            json!({
                "method":"auth.login","username":"admin","password":"admin"
            }),
            true,
        )
        .await;
        assert_eq!(auth["data"]["must_change_password"], true);
        let token = &auth["data"]["token"];
        let (denied, _) =
            exchange(&app, 3, json!({"method":"config.get","token":token}), true).await;
        assert_eq!(denied["error"], "password_change_required");
        let (password, _) = exchange(
            &app,
            4,
            json!({
                "method":"auth.password","token":token,"old":"admin","new":"local-hid-test-password"
            }),
            true,
        )
        .await;
        assert_eq!(password["ok"], true);
        let (patch, _) = exchange(
            &app,
            5,
            json!({
                "method":"config.patch","token":token,
                "patch":{"usb":{"telemetry":false,"mouse_abs":false},"panel":{"brightness":40}}
            }),
            true,
        )
        .await;
        assert_eq!(patch["data"]["config"]["panel"]["brightness"], 40);
        assert_eq!(patch["data"]["budget"]["in"], 5);
        assert_eq!(patch["data"]["applied_usb"]["telemetry"], true);
        let (refused, _) = exchange(
            &app,
            6,
            json!({
                "method":"config.patch","token":token,"patch":{"usb":{"companion":false}}
            }),
            true,
        )
        .await;
        assert_eq!(refused["error"], "usb_companion_required");
        let (accepted, total) =
            exchange(&app, 7, json!({"method":"usb.apply","token":token}), false).await;
        assert_eq!(accepted["data"]["accepted"], true);
        assert_eq!(app.applied_usb()["telemetry"], true);
        input(&app, &format!("@7:{total}"), &[]);
        tokio::time::timeout(Duration::from_secs(2), async {
            while app.applied_usb()["telemetry"] == true {
                tokio::time::sleep(Duration::from_millis(2)).await;
            }
        })
        .await
        .unwrap();
        assert_eq!(app.applied_usb()["companion"], true);
        assert!(app.mcp.host.reserve_wire().is_some());
    }

    #[tokio::test]
    async fn update_enrollment_requires_password_change_and_last_hid_ack() {
        let dir = tempfile::tempdir().unwrap();
        let app = App::new(dir.path(), true).unwrap();
        let (anonymous, _) = exchange(&app, 1, json!({"method":"update.bulk"}), true).await;
        assert_eq!(anonymous["error"], "unauthenticated");
        let login = app
            .usb_login(json!({"username":"admin","password":"admin"}))
            .await
            .unwrap();
        let session = login["token"].as_str().unwrap();
        let request = json!({"method":"update.bulk","token":session});
        let (denied, _) = exchange(&app, 2, request.clone(), true).await;
        assert_eq!(denied["error"], "password_change_required");
        app.usb_password(
            session,
            json!({"old":"admin","new":"local-updater-test-password"}),
        )
        .await
        .unwrap();
        let mut events = app.events.subscribe();
        let (enrolled, total) = exchange(&app, 3, request, false).await;
        assert_eq!(enrolled["data"]["accepted"], true);
        let ticket = enrolled["data"]["ticket"].as_str().unwrap();
        assert_ne!(ticket, session);
        assert_eq!(ticket.len(), 32);
        assert!(ticket
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)));
        assert!(matches!(
            events.try_recv(),
            Err(tokio::sync::broadcast::error::TryRecvError::Empty)
        ));
        input(&app, &format!("@3:{total}"), &[]);
        assert_eq!(
            tokio::time::timeout(Duration::from_secs(2), events.recv())
                .await
                .unwrap()
                .unwrap(),
            "usb_reenumerated"
        );
    }

    #[tokio::test]
    async fn dropped_fragments_release_the_shared_wire() {
        let dir = tempfile::tempdir().unwrap();
        let app = App::new(dir.path(), true).unwrap();
        input(&app, ">33:2/2:", b"missing-first");
        assert!(app.mcp.host.reserve_wire().is_some());
        input(&app, ">33:1/2:", b"{\"method\":");
        input(&app, ">33:1/2:", b"{\"method\":");
        assert!(app.mcp.host.reserve_wire().is_none());
        app.companion
            .wire
            .lock()
            .unwrap()
            .link
            .as_mut()
            .unwrap()
            .activity -= IDLE;
        app.companion.expire(&app);
        let (pong, _) = exchange(&app, 34, json!({"method":"ping"}), true).await;
        assert_eq!(pong["data"]["protocol"], 1);
    }

    fn publish(applications: usize, cover: usize) -> Value {
        let rows: Vec<Value> = (0..applications)
            .map(|i| {
                json!({"name":format!("{i:02}{}", "a".repeat(94)),"cpu_pct":1.5,
                       "memory_bytes":123_456_789,"disk_bps":4096,"gpu_pct":null})
            })
            .collect();
        json!({"method":"dashboard.publish","data":{
            "applications":rows,
            "media":{"id":"track","title":"t","artist":"a","source":"s","playing":true,
                     "position_s":1,"duration_s":2,"cover":"A".repeat(cover)}
        }})
    }

    #[tokio::test]
    async fn publish_with_a_256_px_cover_and_24_applications_exceeds_16_kib() {
        let dir = tempfile::tempdir().unwrap();
        let app = App::new(dir.path(), true).unwrap();
        let request = publish(24, 32_768);
        let size = serde_json::to_vec(&request).unwrap().len();
        assert!((MAX_REPLY + 1..=MAX_REQUEST).contains(&size), "{size}");
        let (reply, _) = exchange(&app, 1, request, true).await;
        assert_eq!(reply["ok"], true, "{reply}");
        let snapshot = app.companion.snapshot();
        assert_eq!(snapshot["applications"].as_array().unwrap().len(), 24);
        assert_eq!(snapshot["media"]["cover"].as_str().unwrap().len(), 32_768);
        // The contract still bounds both fields.
        let (reply, _) = exchange(&app, 2, publish(25, 4), true).await;
        assert_eq!(reply["error"], "invalid_body", "{reply}");
        let (reply, _) = exchange(&app, 3, publish(1, 32_772), true).await;
        assert_eq!(reply["error"], "invalid_body", "{reply}");
    }

    fn padded_ping(size: usize) -> Vec<u8> {
        let mut request = br#"{"method":"ping","pad":""#.to_vec();
        let tail = br#""}"#;
        request.resize(size - tail.len(), b'x');
        request.extend_from_slice(tail);
        request
    }

    #[tokio::test]
    async fn requests_up_to_48_kib_are_accepted_and_larger_ones_refused() {
        let dir = tempfile::tempdir().unwrap();
        let app = App::new(dir.path(), true).unwrap();
        let exact: Value = serde_json::from_slice(&padded_ping(MAX_REQUEST)).unwrap();
        let (pong, _) = exchange(&app, 1, exact, true).await;
        assert_eq!(pong["data"]["protocol"], 1);

        // One byte too many still fits the part count, so the last fragment is dropped unacknowledged.
        let request = padded_ping(MAX_REQUEST + 1);
        let count = request.len().div_ceil(PAYLOAD);
        assert!(count <= MAX_PARTS);
        for (index, chunk) in request.chunks(PAYLOAD).enumerate() {
            input(&app, &format!(">2:{}/{count}:", index + 1), chunk);
        }
        tokio::time::sleep(Duration::from_millis(20)).await;
        {
            let wire = app.companion.wire.lock().unwrap();
            let Stage::Receive { next, bytes } = &wire.link.as_ref().unwrap().stage else {
                panic!("an oversized request must not execute");
            };
            assert_eq!(*next, count);
            assert!(bytes.len() <= MAX_REQUEST);
        }
        app.companion
            .wire
            .lock()
            .unwrap()
            .link
            .as_mut()
            .unwrap()
            .activity -= IDLE;
        app.companion.expire(&app);
        assert!(app.mcp.host.reserve_wire().is_some());

        // More parts than a 48 KiB request needs never open a link.
        input(&app, &format!(">3:1/{}:", MAX_PARTS + 1), b"{");
        assert!(app.companion.wire.lock().unwrap().link.is_none());
        assert!(app.mcp.host.reserve_wire().is_some());
    }

    #[test]
    fn replies_stay_capped_at_16_kib() {
        let fits = encode_reply(Ok(json!({"text":"x".repeat(MAX_REPLY - 40)})));
        assert!(fits.len() <= MAX_REPLY);
        assert_eq!(serde_json::from_slice::<Value>(&fits).unwrap()["ok"], true);
        let large = encode_reply(Ok(json!({"text":"x".repeat(MAX_REPLY)})));
        assert_eq!(
            serde_json::from_slice::<Value>(&large).unwrap(),
            json!({"ok":false,"error":"reply_too_large"})
        );
    }

    #[test]
    fn microphone_report_reports_raw_only_strength_and_postfilter() {
        let on = json!({"microphone":{"directional":true}});
        let off = json!({"microphone":{"directional":false}});
        let report = |full, strength, flags| {
            Some(MicrophoneReport {
                full,
                strength,
                flags,
            })
        };
        assert_eq!(
            microphone_report(&on, None),
            json!({"raw_only":false,"effective_strength":null,
                   "postfilter_supported":null,"postfilter_active":null})
        );
        assert_eq!(
            microphone_report(&on, report(false, 0, 0)),
            json!({"raw_only":true,"effective_strength":0,
                   "postfilter_supported":false,"postfilter_active":"wiener"})
        );
        assert_eq!(
            microphone_report(&on, report(true, 63, 1)),
            json!({"raw_only":false,"effective_strength":63,
                   "postfilter_supported":true,"postfilter_active":"wiener"})
        );
        assert_eq!(
            microphone_report(&on, report(true, 30, 3)),
            json!({"raw_only":false,"effective_strength":30,
                   "postfilter_supported":true,"postfilter_active":"gtcrn"})
        );
        assert_eq!(
            microphone_report(&off, report(false, 40, 0)),
            json!({"raw_only":false,"effective_strength":40,
                   "postfilter_supported":false,"postfilter_active":"wiener"})
        );
    }

    #[tokio::test]
    async fn microphone_section_is_patchable_validated_and_reported() {
        let dir = tempfile::tempdir().unwrap();
        let app = App::new(dir.path(), true).unwrap();
        let login = app
            .usb_login(json!({"username":"admin","password":"admin"}))
            .await
            .unwrap();
        let token = login["token"].as_str().unwrap();
        app.usb_password(
            token,
            json!({"old":"admin","new":"local-mic-test-password"}),
        )
        .await
        .unwrap();
        let reply = patch(
            &app,
            token,
            &json!({"microphone":{"denoise_strength":70,"layout":"key3_ref"}}),
        )
        .unwrap();
        assert_eq!(reply["config"]["microphone"]["denoise_strength"], 70);
        assert_eq!(reply["config"]["microphone"]["layout"], "key3_ref");
        assert_eq!(reply["config"]["microphone"]["directional"], true);
        assert_eq!(reply["config"]["microphone"]["postfilter"], "wiener");
        assert_eq!(
            reply["microphone_report"],
            json!({"raw_only":false,"effective_strength":null,
                   "postfilter_supported":null,"postfilter_active":null})
        );
        assert!(reply.get("microphone_status").is_none());
        let reply = patch(&app, token, &json!({"microphone":{"postfilter":"gtcrn"}})).unwrap();
        assert_eq!(reply["config"]["microphone"]["postfilter"], "gtcrn");
        assert_eq!(reply["config"]["microphone"]["denoise_strength"], 70);
        for bad in [
            json!({"microphone":{"denoise_strength":101}}),
            json!({"microphone":{"denoise_strength":-1}}),
            json!({"microphone":{"layout":"key5"}}),
            json!({"microphone":{"postfilter":"rnnoise"}}),
            json!({"microphone":{"postfilter":1}}),
        ] {
            assert_eq!(patch(&app, token, &bad).unwrap_err().code, "invalid_config");
        }
        assert_eq!(app.config()["microphone"]["denoise_strength"], 70);
        assert_eq!(app.config()["microphone"]["postfilter"], "gtcrn");
    }
}
