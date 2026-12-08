mod common;
use serde_json::json;
use std::{path::Path, process::Command};

#[test]
fn every_usb_budget_matches_the_shipped_script() {
    let script = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../os/buildroot/board/kvmpanel/rootfs-overlay/usr/sbin/kvmpanel-gadget");
    let fields = [
        ("keyboard", "KEYBOARD"),
        ("mouse_rel", "REL_MOUSE"),
        ("mouse_abs", "ABS_MOUSE"),
        ("mouse_merge", "MERGE_MICE"),
        ("storage", "STORAGE"),
        ("net", "NETWORK"),
        ("acm", "ACM"),
        ("microphone", "MICROPHONE"),
        ("telemetry", "TELEMETRY"),
        ("companion", "COMPANION"),
    ];
    for mask in 0..(1 << fields.len()) {
        let mut usb = json!({"net_mode":"ncm"});
        let mut sh = Command::new("sh");
        sh.arg(&script).arg("budget");
        for (bit, (field, key)) in fields.iter().enumerate() {
            let on = mask & (1 << bit) != 0;
            usb[*field] = on.into();
            sh.env(
                key,
                match (*key, on) {
                    ("NETWORK", true) => "ncm",
                    ("NETWORK", false) => "off",
                    (_, true) => "1",
                    (_, false) => "0",
                },
            );
        }
        let budget = kvmd::usb_budget(&usb);
        let output = sh.output().unwrap();
        assert_eq!(output.status.success(), budget["fits"] == true, "{usb}");
        assert_eq!(
            String::from_utf8(output.stdout).unwrap().trim(),
            format!(
                "USB0 endpoints: IN {}/5, OUT {}/5",
                budget["in"], budget["out"]
            )
        );
    }
}

#[tokio::test]
async fn cannot_remove_storage_while_an_image_is_in_use() {
    let s = common::Server::new().await;
    let a = s.login("admin", "admin").await;
    let mounted = s
        .call(
            "POST",
            "/api/media/mount",
            &a,
            Some(json!({"root":"sd","path":"/images/ubuntu-24.04.iso","mode":"cdrom"})),
        )
        .await;
    assert!(mounted.status().is_success());
    s.app
        .patch_config(&json!({"usb":{"storage":false}}), None)
        .unwrap();
    let r = s.call("POST", "/api/usb/apply", &a, None).await;
    assert_eq!(r.status(), 409);
    assert_eq!(
        r.json::<serde_json::Value>().await.unwrap()["error"],
        "in_use"
    );
    assert_eq!(s.app.storage.status()["mode"], "cdrom");
    s.app.storage.eject().unwrap();
    s.app.apply_usb().unwrap();
}

fn budget_with_passthrough(dir: &Path, envs: &[(&str, &str)]) -> std::process::Output {
    let script = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../os/buildroot/board/kvmpanel/rootfs-overlay/usr/sbin/kvmpanel-gadget");
    let mut sh = Command::new("sh");
    sh.arg(&script).arg("budget").env("PASSTHROUGH_DIR", dir);
    sh.envs(envs.iter().copied());
    sh.output().unwrap()
}

#[test]
fn passthrough_endpoints_count_in_the_script_budget() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("endpoints"), "1 1\n").unwrap();
    std::fs::create_dir(dir.path().join("hid.pt0")).unwrap();

    let full = budget_with_passthrough(dir.path(), &[]);
    assert!(!full.status.success());
    assert_eq!(
        String::from_utf8_lossy(&full.stdout).trim(),
        "USB0 endpoints: IN 6/5, OUT 2/5"
    );

    let fits = budget_with_passthrough(dir.path(), &[("MICROPHONE", "0")]);
    assert!(fits.status.success(), "{fits:?}");
    assert_eq!(
        String::from_utf8_lossy(&fits.stdout).trim(),
        "USB0 endpoints: IN 5/5, OUT 2/5"
    );

    std::fs::create_dir(dir.path().join("hid.pt1")).unwrap();
    std::fs::create_dir(dir.path().join("hid.pt2")).unwrap();
    std::fs::write(dir.path().join("endpoints"), "0 0\n").unwrap();
    let hids = budget_with_passthrough(dir.path(), &[("MICROPHONE", "0")]);
    assert!(!hids.status.success());
    assert!(String::from_utf8_lossy(&hids.stderr).contains("HID instance budget exceeded"));
}
