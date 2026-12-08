use reqwest::{Client, Method, Response};
use serde_json::{json, Value};
use std::{fs, net::TcpListener, os::unix::fs::PermissionsExt, path::Path, time::Duration};
use tokio::{
    process::{Child, Command},
    time::{sleep, timeout},
};

const API: &str = "/api/usb/passthrough";
const PROXY: &str = r#"#!/bin/sh
set -eu
case "$1" in
list)
    if [ "$3" = offline:3240 ]; then
        echo '{"error":"connect"}'
        exit 1
    fi
    echo '{"devices":[{"busid":"1-1"}]}'
    ;;
detach)
    echo "$3" >> "${0%/*}/detached"
    ;;
run)
    busid=$5
    echo '{"event":"attached","port":2}'
    case "$busid" in
    1-5)
        echo '{"event":"device","vendor":4176,"product":1031,"speed":"full","interfaces":[{"number":0,"backend":"hid","in":1,"out":0},{"number":1,"backend":"hid","in":1,"out":0},{"number":2,"backend":"hid","in":1,"out":0},{"number":3,"backend":"hid","in":1,"out":0},{"number":4,"backend":"hid","in":1,"out":0}]}'
        ;;
    1-6)
        echo '{"event":"device","vendor":4176,"product":1031,"speed":"full","interfaces":[{"number":0,"backend":"hid","in":1,"out":0},{"number":1,"backend":"hid","in":1,"out":0},{"number":2,"backend":"hid","in":1,"out":0}]}'
        ;;
    1-4)
        echo '{"event":"device","vendor":4176,"product":1031,"speed":"full","interfaces":[{"number":1,"backend":"ffs","in":3,"out":1}]}'
        ;;
    *)
        echo '{"event":"device","vendor":4176,"product":1031,"speed":"full","interfaces":[{"number":1,"backend":"hid","in":1,"out":1}]}'
        ;;
    esac
    IFS= read -r select
    if [ "$busid" = 1-6 ]; then
        [ "$select" = '{"select":[{"backend":"hid","interface":0},{"backend":"hid","interface":1},{"backend":"ffs","interface":2}]}' ]
        echo '{"event":"prepared","in":3,"out":0,"hid":2}'
    else
        [ "$select" = '{"select":[{"backend":"hid","interface":1}]}' ]
        echo '{"event":"prepared","in":1,"out":1,"hid":1}'
    fi
    [ "$busid" != 1-2 ] || exit 1
    echo '{"event":"running"}'
    if [ "$busid" = 1-3 ]; then
        while [ ! -f "$7/stop" ]; do sleep 0.01; done
        echo '{"event":"stopped","reason":"remote_disconnected"}'
        exit 1
    fi
    IFS= read -r end || :
    ;;
esac
"#;

struct Sim {
    dir: tempfile::TempDir,
    child: Child,
    client: Client,
    url: String,
    cookie: String,
}

impl Sim {
    async fn start(setup: impl FnOnce(&Path)) -> Self {
        let dir = tempfile::tempdir().unwrap();
        let proxy = dir.path().join("proxy.sh");
        fs::write(&proxy, PROXY).unwrap();
        fs::set_permissions(&proxy, fs::Permissions::from_mode(0o700)).unwrap();
        fs::File::create(dir.path().join("gadget.jsonl")).unwrap();
        setup(dir.path());
        Self::launch(dir).await
    }

    async fn launch(dir: tempfile::TempDir) -> Self {
        // The probed port is free again until kvmd binds it, so a concurrent
        // launch could pick the same one and the health check below would
        // reach the other test's kvmd. Launch one kvmd at a time.
        static LAUNCH: tokio::sync::Mutex<()> = tokio::sync::Mutex::const_new(());
        let _launch = LAUNCH.lock().await;
        let addr = TcpListener::bind("127.0.0.1:0")
            .unwrap()
            .local_addr()
            .unwrap();
        let child = Command::new(env!("CARGO_BIN_EXE_kvmd"))
            .args(["--sim", "--data-dir"])
            .arg(dir.path())
            .args(["--panel"])
            .arg(dir.path().join("panel.sock"))
            .args(["--listen", &addr.to_string()])
            .env("KVMD_USBPROXY", dir.path().join("proxy.sh"))
            .kill_on_drop(true)
            .spawn()
            .unwrap();
        let mut sim = Self {
            dir,
            child,
            client: Client::builder().no_proxy().build().unwrap(),
            url: format!("http://{addr}"),
            cookie: String::new(),
        };
        timeout(Duration::from_secs(10), async {
            while sim
                .client
                .get(format!("{}/api/health", sim.url))
                .send()
                .await
                .is_err()
            {
                sleep(Duration::from_millis(10)).await;
            }
        })
        .await
        .unwrap();
        assert!(sim.child.try_wait().unwrap().is_none(), "kvmd exited");
        let login = sim
            .call(
                "POST",
                "/api/auth/login",
                Some(json!({"username":"admin","password":"admin"})),
            )
            .await;
        assert_eq!(login.status(), 200);
        sim.cookie = login.headers()["set-cookie"]
            .to_str()
            .unwrap()
            .split(';')
            .next()
            .unwrap()
            .into();
        sim
    }

    async fn call(&self, method: &str, path: &str, body: Option<Value>) -> Response {
        let mut req = self.client.request(
            Method::from_bytes(method.as_bytes()).unwrap(),
            format!("{}{path}", self.url),
        );
        if !self.cookie.is_empty() {
            req = req.header("cookie", &self.cookie);
        }
        if let Some(v) = body {
            req = req.json(&v);
        }
        req.send().await.unwrap()
    }

    async fn probe(&self, busid: &str) -> Value {
        ok(self
            .call(
                "POST",
                &format!("{API}/probe"),
                Some(json!({"server":"test:3240","busid":busid})),
            )
            .await)
        .await
    }

    async fn connect(&self, interfaces: &[u8], dry_run: bool) -> Response {
        self.call(
            "POST",
            &format!("{API}/connect"),
            Some(json!({"interfaces":interfaces,"dry_run":dry_run})),
        )
        .await
    }

    async fn state(&self) -> Value {
        ok(self.call("GET", API, None).await).await
    }

    async fn applied(&self) -> Value {
        ok(self.call("GET", "/api/usb/applied", None).await).await["usb"].clone()
    }

    fn gadget_calls(&self) -> Vec<Value> {
        fs::read_to_string(self.dir.path().join("gadget.jsonl"))
            .unwrap()
            .lines()
            .map(|line| serde_json::from_str(line).unwrap())
            .collect()
    }
}

async fn ok(response: Response) -> Value {
    let status = response.status();
    let value: Value = response.json().await.unwrap();
    assert_eq!(status, 200, "{value}");
    value
}

#[tokio::test]
async fn fido_connect_releases_microphone_and_restores_on_disconnect() {
    let sim = Sim::start(|_| {}).await;
    let original = sim.applied().await;
    let probe = sim.probe("1-1").await;
    assert_eq!(probe["vendor"], 4176);
    assert_eq!(sim.state().await["state"], "ready");
    let dry = ok(sim.connect(&[1], true).await).await;
    assert_eq!(
        dry,
        json!({"plan":{"released":["microphone"],"in":5,"out":2}})
    );
    assert!(sim.gadget_calls().is_empty());
    assert_eq!(ok(sim.connect(&[1], false).await).await, dry);
    assert_eq!(sim.state().await["state"], "active");
    assert_eq!(sim.applied().await, original);
    assert_eq!(sim.gadget_calls()[0]["usb"]["microphone"], false);
    assert_eq!(sim.gadget_calls()[0]["usb"]["keyboard"], true);
    assert_eq!(
        sim.gadget_calls()[0]["extra"]["PASSTHROUGH_DIR"],
        sim.dir.path().join("pt").to_str().unwrap()
    );
    ok(sim.call("POST", &format!("{API}/disconnect"), None).await).await;
    assert_eq!(sim.state().await["state"], "idle");
    assert_eq!(sim.gadget_calls()[1]["usb"], original);
    assert!(!sim.dir.path().join("pt/session.json").exists());
}

#[tokio::test]
async fn proxy_exit_during_switch_restores_snapshot() {
    let sim = Sim::start(|_| {}).await;
    let original = sim.applied().await;
    sim.probe("1-2").await;
    assert!(sim.connect(&[1], false).await.status().is_server_error());
    let state = sim.state().await;
    assert_eq!(state["state"], "idle");
    assert!(state["error"].as_str().is_some_and(|s| !s.is_empty()));
    assert_eq!(sim.gadget_calls().last().unwrap()["usb"], original);
    assert_eq!(
        fs::read_to_string(sim.dir.path().join("detached")).unwrap(),
        "2\n"
    );
    assert!(!sim.dir.path().join("pt/session.json").exists());
}

#[tokio::test]
async fn apply_usb_is_refused_while_passthrough_is_active() {
    let sim = Sim::start(|_| {}).await;
    sim.probe("1-1").await;
    ok(sim.connect(&[1], false).await).await;
    for path in ["/api/usb/apply", "/api/update/apply"] {
        let response = sim.call("POST", path, None).await;
        assert_eq!(response.status(), 409);
        assert_eq!(
            response.json::<Value>().await.unwrap()["error"],
            "passthrough_active"
        );
    }
    assert_eq!(sim.state().await["state"], "active");
    assert_eq!(sim.gadget_calls().len(), 1);
    ok(sim.call("POST", &format!("{API}/disconnect"), None).await).await;
}

#[tokio::test]
async fn startup_restores_leftover_passthrough() {
    let snapshot = json!({"keyboard":true,"mouse_rel":true,"storage":false,"microphone":false});
    let sim = Sim::start(|dir| {
        fs::create_dir(dir.join("pt")).unwrap();
        fs::write(
            dir.join("pt/session.json"),
            json!({"pid":0,"port":7,"usb":snapshot}).to_string(),
        )
        .unwrap();
    })
    .await;
    assert_eq!(sim.state().await["state"], "idle");
    assert_eq!(sim.gadget_calls()[0]["usb"], snapshot);
    assert_eq!(sim.gadget_calls().len(), 1);
    assert_eq!(
        fs::read_to_string(sim.dir.path().join("detached")).unwrap(),
        "7\n"
    );
    assert!(!sim.dir.path().join("pt/session.json").exists());
}

#[tokio::test]
async fn restart_kills_leftover_proxy_and_restores_active_snapshot() {
    let mut sim = Sim::start(|_| {}).await;
    let original = sim.applied().await;
    sim.probe("1-3").await;
    ok(sim.connect(&[1], false).await).await;
    let journal = sim.dir.path().join("pt/session.json");
    let snapshot: Value = serde_json::from_slice(&fs::read(&journal).unwrap()).unwrap();
    assert_eq!(snapshot["usb"], original);
    assert_eq!(snapshot["port"], 2);
    let cmdline = format!("/proc/{}/cmdline", snapshot["pid"]);
    assert!(!fs::read(&cmdline).unwrap().is_empty());
    sim.child.kill().await.unwrap();

    let sim = Sim::launch(sim.dir).await;
    assert_eq!(sim.state().await["state"], "idle");
    assert_eq!(sim.gadget_calls().last().unwrap()["usb"], original);
    assert!(!journal.exists());
    assert!(fs::read(cmdline).map_or(true, |args| args.is_empty()));
    assert_eq!(
        fs::read_to_string(sim.dir.path().join("detached")).unwrap(),
        "2\n"
    );
}

#[tokio::test]
async fn endpoints_full_reports_hid_missing() {
    let sim = Sim::start(|_| {}).await;
    sim.probe("1-5").await;
    let response = sim.connect(&[0, 1, 2, 3, 4], false).await;
    assert_eq!(response.status(), 409);
    let error: Value = response.json().await.unwrap();
    assert_eq!(error["error"], "endpoints_full");
    assert!(error["detail"]["hid_missing"].as_u64().unwrap() >= 1);
    assert!(sim.gadget_calls().is_empty());
    ok(sim.call("POST", &format!("{API}/disconnect"), None).await).await;
}

#[tokio::test]
async fn active_proxy_stop_restores_without_reconnecting() {
    let sim = Sim::start(|_| {}).await;
    let original = sim.applied().await;
    sim.probe("1-3").await;
    ok(sim.connect(&[1], false).await).await;
    fs::write(sim.dir.path().join("pt/stop"), "").unwrap();
    let state = timeout(Duration::from_secs(5), async {
        loop {
            let state = sim.state().await;
            if state["state"] == "idle" {
                break state;
            }
            sleep(Duration::from_millis(10)).await;
        }
    })
    .await
    .unwrap();
    assert_eq!(state["error"], "remote_disconnected");
    assert_eq!(sim.gadget_calls().last().unwrap()["usb"], original);
}

#[tokio::test]
async fn writable_media_is_kept_when_endpoints_are_full() {
    let sim = Sim::start(|_| {}).await;
    ok(sim
        .call(
            "POST",
            "/api/media/mount",
            Some(
                json!({"root":"sd","path":"/backup/pc-2026-10.img","mode":"disk","readonly":false}),
            ),
        )
        .await)
    .await;
    sim.probe("1-4").await;
    let response = sim.connect(&[1], false).await;
    assert_eq!(response.status(), 409);
    let error: Value = response.json().await.unwrap();
    assert_eq!(error["error"], "endpoints_full");
    assert_eq!(error["detail"]["in_missing"], 1);
    assert!(sim.gadget_calls().is_empty());
    ok(sim.call("POST", &format!("{API}/disconnect"), None).await).await;
}

#[tokio::test]
async fn hid_falls_back_to_ffs_and_storage_cannot_mount_until_restored() {
    let sim = Sim::start(|_| {}).await;
    sim.probe("1-6").await;
    let reply = ok(sim.connect(&[0, 1, 2], false).await).await;
    assert_eq!(
        reply["plan"]["released"],
        json!(["microphone", "mouse_merge", "storage"])
    );
    let media = json!({"root":"sd","path":"/images/ubuntu-24.04.iso","mode":"cdrom"});
    let mount = sim
        .call("POST", "/api/media/mount", Some(media.clone()))
        .await;
    assert_eq!(mount.status(), 409);
    assert_eq!(mount.json::<Value>().await.unwrap()["error"], "in_use");
    ok(sim.call("POST", &format!("{API}/disconnect"), None).await).await;
    ok(sim.call("POST", "/api/media/mount", Some(media)).await).await;
}

#[tokio::test]
async fn lists_devices_and_reports_unreachable_servers() {
    let sim = Sim::start(|_| {}).await;
    let path = format!("{API}/devices");
    let devices = ok(sim
        .call("POST", &path, Some(json!({"server":"test:3240"})))
        .await)
    .await;
    assert_eq!(devices["devices"], json!([{"busid":"1-1"}]));
    let response = sim
        .call("POST", &path, Some(json!({"server":"offline:3240"})))
        .await;
    assert_eq!(response.status(), 502);
    assert_eq!(
        response.json::<Value>().await.unwrap()["error"],
        "passthrough_unreachable"
    );
}
