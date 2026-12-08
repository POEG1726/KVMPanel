//! Passthrough resource budget: what a remote device needs and what the
//! current USB0 combination can give it.
use crate::config::usb_budget;
use serde::Serialize;
use serde_json::Value;

/// Endpoints and HID instances a passthrough device adds to USB0.
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq, Serialize)]
pub struct Need {
    pub r#in: u8,
    pub out: u8,
    pub hid: u8,
}

/// A combination that fits, and the functions released to make it fit.
#[derive(Debug, Serialize)]
pub struct Plan {
    pub usb: Value,
    pub released: Vec<&'static str>,
}

/// What is still missing after every releasable function is released.
#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Missing {
    pub in_missing: u8,
    pub out_missing: u8,
    pub hid_missing: u8,
}

// The T113-i MUSB has five endpoints per direction; f_hid has HIDG_MINORS = 4.
const IN_LIMIT: u8 = 5;
const OUT_LIMIT: u8 = 5;
const HID_LIMIT: u8 = 4;

// Functions may only be released in this order (design 5.3).
const RELEASE_ORDER: [&str; 5] = ["microphone", "acm", "net", "mouse_merge", "storage"];

/// `f_hid` instances the combination creates, matching kvmpanel-gadget.
pub fn hid_instances(usb: &Value) -> u8 {
    let on = |key: &str| usb[key] == true;
    let merged = on("mouse_rel") && on("mouse_abs") && on("mouse_merge");
    let mice = if merged {
        1
    } else {
        on("mouse_rel") as u8 + on("mouse_abs") as u8
    };
    let telemetry = (on("telemetry") || on("companion")) && !on("mouse_abs");
    on("keyboard") as u8 + mice + telemetry as u8
}

type Used = (u8, u8, u8);

fn usage(usb: &Value) -> Used {
    let budget = usb_budget(usb);
    let endpoints = |key: &str| budget[key].as_u64().unwrap_or(0).min(u8::MAX as u64) as u8;
    (endpoints("in"), endpoints("out"), hid_instances(usb))
}

/// Gap over a limit. Adds in u16 so a large need cannot saturate the gap down,
/// and caps the reported gap at 255.
fn gap(used: u8, need: u8, limit: u8) -> u8 {
    (used as u16)
        .saturating_add(need as u16)
        .saturating_sub(limit as u16)
        .min(u8::MAX as u16) as u8
}

fn missing(usb: &Value, need: Need) -> Missing {
    let (in_used, out_used, hid_used) = usage(usb);
    Missing {
        in_missing: gap(in_used, need.r#in, IN_LIMIT),
        out_missing: gap(out_used, need.out, OUT_LIMIT),
        hid_missing: gap(hid_used, need.hid, HID_LIMIT),
    }
}

fn fits(usb: &Value, need: Need) -> bool {
    let m = missing(usb, need);
    m.in_missing == 0 && m.out_missing == 0 && m.hid_missing == 0
}

/// Release one function if it is on and that frees something.
fn release(usb: &mut Value, item: &str, storage_free: bool) -> bool {
    let on = |key: &str| usb[key] == true;
    let mut next = usb.clone();
    match item {
        "microphone" if on("microphone") => next["microphone"] = false.into(),
        "acm" if on("acm") => next["acm"] = false.into(),
        "net" if on("net") => next["net"] = false.into(),
        "mouse_merge" if on("mouse_rel") && on("mouse_abs") && !on("mouse_merge") => {
            next["mouse_merge"] = true.into()
        }
        "storage" if on("storage") && storage_free => next["storage"] = false.into(),
        _ => return false,
    }
    let (before, after) = (usage(usb), usage(&next));
    let frees_something = after.0 <= before.0 && after.1 <= before.1 && after.2 <= before.2;
    if !frees_something || after == before {
        return false;
    }
    *usb = next;
    true
}

/// Fit a passthrough device into USB0, releasing functions in the fixed
/// order. Keyboard and mice are never released, and storage only when free.
pub fn plan(usb: &Value, need: Need, storage_free: bool) -> Result<Plan, Missing> {
    let mut current = usb.clone();
    let mut released: Vec<&'static str> = Vec::new();
    if fits(&current, need) {
        return Ok(Plan {
            usb: current,
            released,
        });
    }
    for item in RELEASE_ORDER {
        if !release(&mut current, item, storage_free) {
            continue;
        }
        released.push(item);
        if fits(&current, need) {
            return Ok(Plan {
                usb: current,
                released,
            });
        }
    }
    Err(missing(&current, need))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn combination(fields: &[(&str, bool)]) -> Value {
        let mut usb = json!({
            "keyboard": false, "mouse_rel": false, "mouse_abs": false, "mouse_merge": false,
            "microphone": false, "storage": false, "net": false, "acm": false,
            "telemetry": false, "companion": false,
        });
        for (key, on) in fields {
            usb[*key] = (*on).into();
        }
        usb
    }

    fn default_usb() -> Value {
        crate::schema::default_config()["usb"].clone()
    }

    // Keyboard, both mice, telemetry, storage and the microphone.
    fn keyboard_mice_microphone_storage() -> Value {
        combination(&[
            ("keyboard", true),
            ("mouse_rel", true),
            ("mouse_abs", true),
            ("telemetry", true),
            ("storage", true),
            ("microphone", true),
        ])
    }

    #[test]
    fn default_profile_releases_microphone_for_fido() {
        let plan = plan(
            &default_usb(),
            Need {
                r#in: 1,
                out: 1,
                hid: 1,
            },
            true,
        )
        .expect("FIDO fits after releasing the microphone");
        assert_eq!(plan.released, ["microphone"]);
        assert_eq!(plan.usb["microphone"], false);
    }

    #[test]
    fn fits_without_release() {
        let mut usb = default_usb();
        usb["microphone"] = false.into();
        let need = Need {
            r#in: 1,
            out: 1,
            hid: 1,
        };
        let plan = plan(&usb, need, true).unwrap();
        assert!(plan.released.is_empty());
        assert_eq!(plan.usb, usb);
        // The wire names Task 8 sends to the web and the Mock.
        assert_eq!(serde_json::to_value(&plan).unwrap()["released"], json!([]));
        assert_eq!(
            serde_json::to_value(need).unwrap(),
            json!({"in": 1, "out": 1, "hid": 1})
        );
    }

    #[test]
    fn storage_in_use_is_never_released() {
        let usb = keyboard_mice_microphone_storage();
        let overflow = plan(
            &usb,
            Need {
                r#in: 3,
                out: 1,
                hid: 0,
            },
            false,
        )
        .expect_err("a busy storage cannot be released");
        assert_eq!(
            overflow,
            Missing {
                in_missing: 1,
                out_missing: 0,
                hid_missing: 0,
            }
        );
        for need in [
            Need::default(),
            Need {
                r#in: 1,
                out: 0,
                hid: 0,
            },
            Need {
                r#in: 2,
                out: 0,
                hid: 1,
            },
        ] {
            let plan = plan(&usb, need, false).expect("these needs fit without storage");
            assert_eq!(plan.usb["storage"], true, "{need:?}");
            assert!(!plan.released.contains(&"storage"), "{need:?}");
        }
    }

    #[test]
    fn huge_need_reports_exact_missing() {
        // Releasing the microphone and merging the mice leaves 3 IN, 1 OUT, 2 HID.
        let overflow = plan(
            &default_usb(),
            Need {
                r#in: 255,
                out: 255,
                hid: 255,
            },
            false,
        )
        .expect_err("no combination pays for 255 endpoints");
        assert_eq!(
            overflow,
            Missing {
                in_missing: 253,
                out_missing: 251,
                hid_missing: 253,
            }
        );
    }

    #[test]
    fn merge_frees_an_in_and_a_hid_instance() {
        let usb = keyboard_mice_microphone_storage();
        assert_eq!(hid_instances(&usb), 3);
        let plan = plan(
            &usb,
            Need {
                r#in: 2,
                out: 1,
                hid: 1,
            },
            true,
        )
        .expect("merging the mice pays for the rest");
        assert_eq!(plan.released, ["microphone", "mouse_merge"]);
        assert_eq!(plan.usb["mouse_merge"], true);
        assert_eq!(hid_instances(&plan.usb), 2);
    }

    #[test]
    fn acm_then_net_release_order() {
        let usb = combination(&[("keyboard", true), ("acm", true), ("net", true)]);
        let plan = plan(
            &usb,
            Need {
                r#in: 0,
                out: 5,
                hid: 0,
            },
            true,
        )
        .expect("both CDC functions can be released");
        assert_eq!(plan.released, ["acm", "net"]);
        assert_eq!(plan.usb["acm"], false);
        assert_eq!(plan.usb["net"], false);
    }

    #[test]
    fn free_storage_is_released_last() {
        let plan = plan(
            &keyboard_mice_microphone_storage(),
            Need {
                r#in: 3,
                out: 1,
                hid: 0,
            },
            true,
        )
        .expect("free storage pays for the rest");
        assert_eq!(plan.released, ["microphone", "mouse_merge", "storage"]);
        assert_eq!(plan.released.last(), Some(&"storage"));
        assert_eq!(plan.usb["storage"], false);
    }

    #[test]
    fn hid_limit_counts() {
        assert_eq!(hid_instances(&default_usb()), 3);
        let mut merged = default_usb();
        merged["mouse_merge"] = true.into();
        assert_eq!(hid_instances(&merged), 2);
        assert_eq!(
            hid_instances(&combination(&[("keyboard", true), ("telemetry", true)])),
            2
        );
    }

    #[test]
    fn keyboard_and_mice_are_never_touched() {
        let keys = [
            "keyboard",
            "mouse_rel",
            "mouse_abs",
            "mouse_merge",
            "microphone",
            "storage",
            "net",
            "acm",
            "telemetry",
            "companion",
        ];
        // Every combination fits these needs once the releasable functions
        // are gone: at most 4 IN, 1 OUT and 3 HID instances stay.
        let needs = [
            Need::default(),
            Need {
                r#in: 1,
                out: 0,
                hid: 0,
            },
            Need {
                r#in: 0,
                out: 0,
                hid: 1,
            },
            Need {
                r#in: 1,
                out: 4,
                hid: 1,
            },
        ];
        for mask in 0..1u16 << keys.len() {
            let mut usb = json!({});
            for (bit, key) in keys.iter().enumerate() {
                usb[*key] = (mask & (1 << bit) != 0).into();
            }
            for need in needs {
                for storage_free in [true, false] {
                    let plan = plan(&usb, need, storage_free).expect("the need always fits");
                    for key in ["keyboard", "mouse_rel", "mouse_abs"] {
                        assert_eq!(plan.usb[key], usb[key], "{usb} {need:?} {storage_free}");
                        assert!(
                            !plan.released.contains(&key),
                            "{usb} {need:?} {storage_free}"
                        );
                    }
                }
            }
        }
    }
}
