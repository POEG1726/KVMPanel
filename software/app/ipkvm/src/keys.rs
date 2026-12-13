//! T113 case keys on the shared KEY_ADC resistor ladder: up, down and OK.
//!
//! `Keys` turns ADC samples into confirmed ladder states; `Gestures` turns those into navigation,
//! brightness and up+down chord events (docs/superpowers/specs/2026-12-12-case-keys-design.md).
use crate::{hardware, panel, App};
use serde_json::json;
use std::{
    env, fs, io,
    path::{Path, PathBuf},
    time::{Duration, Instant},
};

const POLL: Duration = Duration::from_millis(20);
const LONG: Duration = Duration::from_millis(700);
// A second key confirmed this soon after an arrow makes a chord instead of a step.
const CHORD_WINDOW: Duration = Duration::from_millis(60);
const REPEAT_DELAY: Duration = Duration::from_millis(400);
const REPEAT_EVERY: Duration = Duration::from_millis(120);
const BRIGHTNESS_EVERY: Duration = Duration::from_millis(300);
const CHORD_HOLD: Duration = Duration::from_millis(2000);
// The STC cuts board power after holding up+down (its BCLK+ and BCLK- pair) for 10 s.
const POWER_CUT: Duration = Duration::from_millis(10_000);
const ADC_MAX: u16 = (1 << 12) - 1;
// At the nominal 1.8 V scale, learn idle from 1.44 V up to the last unclipped code.
const IDLE_RAW: std::ops::RangeInclusive<u16> = 3277..=(ADC_MAX - 1);
// One effective 8-bit count in the 12-bit IIO value, about 7 mV.
const STABLE_COUNTS: u16 = 16;
const CALIBRATION_SAMPLES: u8 = 3;

/// Ladder states. Plus, Minus and Func are the old key names of up, down and OK.
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
enum State {
    Idle,
    Plus,
    Minus,
    Both,
    Func,
    PlusFunc,
    MinusFunc,
    #[default]
    Invalid,
}

// Midpoints of the closest edges of adjacent tolerance intervals, highest first.
const WINDOWS: [(f64, State); 7] = [
    (0.928_031, State::Idle),
    (0.775_632, State::Plus),
    (0.624_595, State::Minus),
    (0.482_820, State::Both),
    (0.344_458, State::Func),
    (0.204_384, State::PlusFunc),
    (0.065_696, State::MinusFunc),
];

#[derive(Default)]
struct Keys {
    baseline: Option<f64>,
    steady: (u16, u8),
    candidate: Option<(State, Instant)>,
    confirmed: State,
}

impl Keys {
    fn reset_input(&mut self) {
        self.steady.1 = 0;
        self.candidate = None;
        self.confirmed = State::Invalid;
    }

    /// Feed one sample; returns the confirmed state after it.
    fn sample(&mut self, raw: u16, now: Instant) -> State {
        if raw == ADC_MAX {
            // Saturation can confirm a release, but it tells us nothing about the actual idle level.
            self.steady.1 = 0;
            self.confirm(State::Idle, now);
            return self.confirmed;
        }
        let (first, count) = &mut self.steady;
        if *count == 0 || raw.abs_diff(*first) > STABLE_COUNTS {
            self.steady = (raw, 1);
        } else {
            *count = count.saturating_add(1);
        }
        let steady = self.steady.1 >= CALIBRATION_SAMPLES;
        let value = f64::from(raw);
        let raise = self.baseline.is_none_or(|base| value >= base * 1.06);
        if raise && IDLE_RAW.contains(&raw) {
            // Wait for a stable higher level before treating it as idle. A
            // correction must not look like an ordinary release.
            self.candidate = None;
            if steady {
                self.baseline = Some(value);
                self.confirmed = State::Idle;
            }
            return self.confirmed;
        }

        let Some(baseline) = self.baseline else {
            self.confirm(State::Invalid, now);
            return self.confirmed;
        };
        let ratio = value / baseline;
        let state = WINDOWS
            .iter()
            .find(|&&(low, _)| ratio >= low)
            .map_or(State::Invalid, |&(_, state)| state);
        self.confirm(state, now);
        if steady
            && state == State::Idle
            && self.confirmed == State::Idle
            && (0.97..=1.03).contains(&ratio)
        {
            self.baseline = Some(baseline + (value - baseline) / 32.);
        }
        self.confirmed
    }

    /// Two consecutive samples in the same window confirm a state.
    fn confirm(&mut self, state: State, now: Instant) {
        if self.candidate.is_some_and(|(same, _)| same == state) {
            self.confirmed = state;
        } else {
            self.candidate = Some((state, now));
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Nav {
    Up,
    Down,
    Ok,
    Back,
}

impl Nav {
    fn name(self) -> &'static str {
        match self {
            Nav::Up => "up",
            Nav::Down => "down",
            Nav::Ok => "ok",
            Nav::Back => "back",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Event {
    /// The keys left idle: a new gesture starts.
    Begin,
    Nav(Nav, bool),
    BackHint,
    Brightness(i8),
    ChordArming,
    ChordTap,
    ChordHold,
    ChordEnd,
    /// All keys released.
    End,
}

#[derive(Debug, Default, Clone, Copy, PartialEq)]
enum Gesture {
    #[default]
    Idle,
    /// An arrow is down; wait CHORD_WINDOW for a second key.
    Pending {
        key: Nav,
        since: Instant,
    },
    Arrow {
        key: Nav,
        next: Instant,
    },
    /// OK is down. `used`: up or down was pressed with it, so its release does nothing.
    Ok {
        used: bool,
        hinted: bool,
        since: Instant,
    },
    OkArrow {
        step: i8,
        next: Instant,
    },
    Chord {
        since: Instant,
        fired: bool,
    },
    /// Ignore everything until all keys are released.
    Wait,
}

fn arrow(state: State) -> Option<Nav> {
    match state {
        State::Plus => Some(Nav::Up),
        State::Minus => Some(Nav::Down),
        _ => None,
    }
}

fn ok_arrow(state: State) -> Option<i8> {
    match state {
        State::PlusFunc => Some(1),
        State::MinusFunc => Some(-1),
        _ => None,
    }
}

#[derive(Default)]
struct Gestures {
    gesture: Gesture,
}

impl Gestures {
    fn reset(&mut self, out: &mut Vec<Event>) {
        if matches!(self.gesture, Gesture::Chord { .. }) {
            out.push(Event::ChordEnd);
        }
        if self.gesture != Gesture::Idle {
            out.push(Event::End);
        }
        self.gesture = Gesture::Idle;
    }

    fn step(&mut self, state: State, now: Instant) -> Vec<Event> {
        let mut out = Vec::new();
        let start_chord = |out: &mut Vec<Event>| {
            out.push(Event::ChordArming);
            Gesture::Chord {
                since: now,
                fired: false,
            }
        };
        let start_brightness = |out: &mut Vec<Event>, step| {
            out.push(Event::Brightness(step));
            Gesture::OkArrow {
                step,
                next: now + REPEAT_DELAY,
            }
        };
        self.gesture = match self.gesture {
            Gesture::Idle => {
                if matches!(state, State::Idle | State::Invalid) {
                    return out;
                }
                out.push(Event::Begin);
                match state {
                    State::Both => start_chord(&mut out),
                    State::Func => Gesture::Ok {
                        used: false,
                        hinted: false,
                        since: now,
                    },
                    s if ok_arrow(s).is_some() => start_brightness(&mut out, ok_arrow(s).unwrap()),
                    s => Gesture::Pending {
                        key: arrow(s).unwrap(),
                        since: now,
                    },
                }
            }
            Gesture::Pending { key, since } => match state {
                s if arrow(s) == Some(key) => {
                    if now.duration_since(since) >= CHORD_WINDOW {
                        out.push(Event::Nav(key, false));
                        Gesture::Arrow {
                            key,
                            next: since + REPEAT_DELAY,
                        }
                    } else {
                        self.gesture
                    }
                }
                State::Both => start_chord(&mut out),
                s if ok_arrow(s).is_some() => start_brightness(&mut out, ok_arrow(s).unwrap()),
                State::Idle => {
                    // A tap shorter than the chord window is still a step.
                    out.push(Event::Nav(key, false));
                    out.push(Event::End);
                    Gesture::Idle
                }
                _ => Gesture::Wait,
            },
            Gesture::Arrow { key, next } => match state {
                s if arrow(s) == Some(key) => {
                    if now >= next {
                        out.push(Event::Nav(key, true));
                        Gesture::Arrow {
                            key,
                            next: next + REPEAT_EVERY,
                        }
                    } else {
                        self.gesture
                    }
                }
                State::Both => start_chord(&mut out),
                s if ok_arrow(s).is_some() => start_brightness(&mut out, ok_arrow(s).unwrap()),
                State::Idle => {
                    out.push(Event::End);
                    Gesture::Idle
                }
                _ => Gesture::Wait,
            },
            Gesture::Ok {
                used,
                hinted,
                since,
            } => match state {
                State::Func => {
                    if !used && !hinted && now.duration_since(since) >= LONG {
                        out.push(Event::BackHint);
                        Gesture::Ok {
                            used,
                            hinted: true,
                            since,
                        }
                    } else {
                        self.gesture
                    }
                }
                s if ok_arrow(s).is_some() => start_brightness(&mut out, ok_arrow(s).unwrap()),
                State::Idle => {
                    if !used {
                        // Back follows the hint the panel showed, so the two always agree.
                        out.push(Event::Nav(if hinted { Nav::Back } else { Nav::Ok }, false));
                    }
                    out.push(Event::End);
                    Gesture::Idle
                }
                _ => Gesture::Wait,
            },
            Gesture::OkArrow { step, next } => match state {
                s if ok_arrow(s) == Some(step) => {
                    if now >= next {
                        out.push(Event::Brightness(step));
                        Gesture::OkArrow {
                            step,
                            next: next + BRIGHTNESS_EVERY,
                        }
                    } else {
                        self.gesture
                    }
                }
                s if ok_arrow(s).is_some() => start_brightness(&mut out, ok_arrow(s).unwrap()),
                State::Func => Gesture::Ok {
                    used: true,
                    hinted: false,
                    since: now,
                },
                State::Idle => {
                    out.push(Event::End);
                    Gesture::Idle
                }
                _ => Gesture::Wait,
            },
            Gesture::Chord { since, fired } => match state {
                State::Both => {
                    if !fired && now.duration_since(since) >= CHORD_HOLD {
                        out.push(Event::ChordHold);
                        Gesture::Chord { since, fired: true }
                    } else {
                        self.gesture
                    }
                }
                State::Invalid => {
                    out.push(Event::ChordEnd);
                    Gesture::Wait
                }
                s => {
                    // Letting go of either key ends the chord.
                    if !fired {
                        out.push(Event::ChordTap);
                    }
                    out.push(Event::ChordEnd);
                    if s == State::Idle {
                        out.push(Event::End);
                        Gesture::Idle
                    } else {
                        Gesture::Wait
                    }
                }
            },
            Gesture::Wait => {
                if state == State::Idle {
                    out.push(Event::End);
                    Gesture::Idle
                } else {
                    Gesture::Wait
                }
            }
        };
        out
    }
}

fn read_raw(path: &Path) -> io::Result<u16> {
    fs::read_to_string(path)?
        .trim()
        .parse::<u16>()
        .ok()
        .filter(|raw| *raw <= ADC_MAX)
        .ok_or(io::ErrorKind::InvalidData.into())
}

async fn shortcut(app: &App, action: &str) -> Result<(), crate::ApiError> {
    match action {
        "stop_mcp" => crate::mcp::stop_from_function_key(app).await,
        "pause_kvm" if app.config()["kvm"]["enabled"] == true => {
            let app = app.clone();
            tokio::task::spawn_blocking(move || {
                app.patch_config(&json!({"kvm":{"enabled":false}}), None)
            })
            .await
            .map_err(io::Error::other)??;
            Ok(())
        }
        "toggle_settings" | "toggle_screen" | "cycle_brightness" => {
            panel::function_key(app, action).await
        }
        _ => Ok(()),
    }
}

/// The next brightness step from `current`, on the tens between 10 and 100.
fn brightness_step(current: u64, step: i8) -> u64 {
    if step > 0 {
        (current / 10 + 1).saturating_mul(10).min(100)
    } else {
        current
            .div_ceil(10)
            .saturating_sub(1)
            .saturating_mul(10)
            .max(10)
    }
}

/// Runs gesture events in order, off the sampling loop.
struct Actions {
    app: App,
    // The gesture woke the screen: it only wakes, except for the chord hold.
    swallow: bool,
}

impl Actions {
    fn chord_hold(&self) -> String {
        self.app.config()["keys"]["chord_hold"]
            .as_str()
            .unwrap_or("none")
            .to_owned()
    }

    async fn handle(&mut self, event: Event) -> Result<(), crate::ApiError> {
        let app = &self.app;
        match event {
            Event::Begin => self.swallow = panel::key_activity(app),
            Event::End => self.swallow = false,
            _ if self.swallow
                && matches!(
                    event,
                    Event::Nav(..) | Event::BackHint | Event::Brightness(_) | Event::ChordTap
                ) => {}
            Event::Nav(key, repeat) => {
                panel::key_event(app, json!({"event":"nav","key":key.name(),"repeat":repeat}))
            }
            Event::BackHint => panel::key_event(app, json!({"event":"back_hint"})),
            Event::Brightness(step) => {
                let app2 = app.clone();
                let level = tokio::task::spawn_blocking(move || {
                    let current = app2.config()["panel"]["brightness"].as_u64().unwrap_or(70);
                    let level = brightness_step(current, step);
                    if level != current {
                        app2.patch_config(&json!({"panel":{"brightness":level}}), None)?;
                    }
                    Ok::<_, crate::ApiError>(level)
                })
                .await
                .map_err(io::Error::other)??;
                panel::key_event(app, json!({"event":"brightness","level":level}));
            }
            Event::ChordArming => panel::key_event(
                app,
                json!({"event":"chord","phase":"arming","action":self.chord_hold(),
                       "remaining_ms":CHORD_HOLD.as_millis() as u64}),
            ),
            Event::ChordTap => {
                let action = app.config()["keys"]["chord_tap"]
                    .as_str()
                    .unwrap_or("none")
                    .to_owned();
                shortcut(app, &action).await?;
            }
            Event::ChordHold => {
                let action = self.chord_hold();
                let result = shortcut(app, &action).await;
                panel::key_event(
                    app,
                    json!({"event":"chord","phase":"fired","action":action,
                           "remaining_ms":(POWER_CUT - CHORD_HOLD).as_millis() as u64}),
                );
                result?;
            }
            Event::ChordEnd => panel::key_event(app, json!({"event":"chord","phase":"end"})),
        }
        Ok(())
    }
}

pub async fn run(app: App) {
    let path = match env::var_os("KVMD_KEY_ADC") {
        Some(path) => Some(PathBuf::from(path)),
        None if !app.sim => hardware::key_adc_path(),
        None => return,
    };
    let Some(path) = path.filter(|p| p.is_file()) else {
        eprintln!("kvmd key ADC: GPADC0 raw node unavailable, case keys skipped");
        return;
    };
    let trace = env::var("KVMD_KEY_ADC_TRACE").as_deref() == Ok("1");
    eprintln!("kvmd key ADC: polling {}", path.display());
    let path = std::sync::Arc::new(path);
    let mut tick = tokio::time::interval(POLL);
    tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
    let mut keys = Keys::default();
    let mut gestures = Gestures::default();
    let mut read_failed = false;
    // Serialize actions without blocking ADC sampling on config writes or MCP cleanup.
    let (actions, mut events) = tokio::sync::mpsc::unbounded_channel();
    tokio::spawn(async move {
        let mut handler = Actions {
            app,
            swallow: false,
        };
        while let Some(event) = events.recv().await {
            if let Err(error) = handler.handle(event).await {
                eprintln!("kvmd key ADC: {event:?} failed: {}", error.code);
            }
        }
    });
    loop {
        tick.tick().await;
        let input = path.clone();
        match tokio::task::spawn_blocking(move || read_raw(&input)).await {
            Ok(Ok(raw)) => {
                let previous_state = keys.confirmed;
                let previous_baseline = keys.baseline;
                let now = Instant::now();
                let state = keys.sample(raw, now);
                if trace
                    || read_failed
                    || keys.confirmed != previous_state
                    || keys
                        .baseline
                        .zip(previous_baseline)
                        .is_some_and(|(new, old)| new >= old * 1.06)
                {
                    eprintln!(
                        "kvmd key ADC: raw={raw} baseline={:.1} state={:?}",
                        keys.baseline.unwrap_or(0.0),
                        keys.confirmed
                    );
                }
                read_failed = false;
                for event in gestures.step(state, now) {
                    if !matches!(event, Event::Nav(_, true) | Event::Brightness(_)) {
                        eprintln!("kvmd key ADC: {event:?}");
                    }
                    if actions.send(event).is_err() {
                        return;
                    }
                }
            }
            error => {
                if !read_failed {
                    eprintln!("kvmd key ADC: cannot read {}: {error:?}", path.display());
                }
                read_failed = true;
                keys.reset_input();
                let mut out = Vec::new();
                gestures.reset(&mut out);
                for event in out {
                    if actions.send(event).is_err() {
                        return;
                    }
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const LEVELS: [(State, [f64; 2]); 8] = [
        (State::Idle, [1627.152, 1671.361]),
        (State::Plus, [1387.561, 1428.017]),
        (State::Minus, [1130.170, 1165.542]),
        (State::Both, [896.405, 926.212]),
        (State::Func, [669.572, 693.111]),
        (State::PlusFunc, [448.052, 464.638]),
        (State::MinusFunc, [216.476, 224.913]),
        (State::Invalid, [0., 0.]),
    ];

    fn raw(millivolts: f64) -> u16 {
        (millivolts * 4096. / 1800.).round() as u16
    }

    struct Test {
        keys: Keys,
        time: Instant,
    }

    impl Test {
        fn new() -> Self {
            Self {
                keys: Keys::default(),
                time: Instant::now(),
            }
        }

        fn step(&mut self, raw: u16) -> State {
            self.time += POLL;
            self.keys.sample(raw, self.time)
        }

        fn settle(&mut self, raw: u16) {
            for _ in 0..3 {
                self.step(raw);
            }
        }
    }

    #[test]
    fn all_states_with_gain_offset_and_resistor_tolerance() {
        for gain in [0.95, 1.05] {
            for offset in [-10., 10.] {
                let counts = |mv| raw(mv * gain + offset);
                for idle in LEVELS[0].1 {
                    for (state, range) in LEVELS {
                        for mv in range {
                            let mut test = Test::new();
                            let idle_raw = counts(idle);
                            test.settle(idle_raw);
                            assert_eq!(test.keys.baseline, Some(f64::from(idle_raw)));
                            let sample = if state == State::Idle {
                                idle_raw
                            } else {
                                counts(mv)
                            };
                            test.settle(sample);
                            assert_eq!(
                                test.keys.confirmed, state,
                                "{gain}, {offset}, {idle}, {mv}"
                            );
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn learns_stable_idle_and_corrects_held_plus_at_boot() {
        let mut test = Test::new();
        let plus = raw(1408. * 1.05 + 10.);
        let idle = raw(1649. * 1.05 + 10.);
        test.settle(0);
        test.settle(raw(681.));
        assert!(test.keys.baseline.is_none());
        test.step(plus);
        test.step(plus + 20);
        test.step(plus);
        test.step(plus);
        assert!(test.keys.baseline.is_none());
        test.step(plus);
        assert_eq!(test.keys.baseline, Some(f64::from(plus)));
        test.step(idle);
        test.step(idle);
        assert_eq!(test.keys.baseline, Some(f64::from(plus)));
        test.step(idle);
        assert_eq!(test.keys.baseline, Some(f64::from(idle)));
        test.settle(idle + 30);
        let updated = test.keys.baseline.unwrap();
        assert!(updated > f64::from(idle) && updated < f64::from(idle + 5));
    }

    #[test]
    fn clipped_idle_at_boot_needs_unclipped_samples_to_calibrate() {
        let mut test = Test::new();
        test.step(ADC_MAX);
        test.step(raw(681.));
        test.step(ADC_MAX);
        assert_eq!(test.keys.confirmed, State::Invalid);
        test.settle(ADC_MAX);
        assert_eq!(test.keys.confirmed, State::Idle);
        assert_eq!(test.keys.baseline, None);

        // Nearby saturated samples must not count as stable calibration samples.
        let idle = ADC_MAX - 5;
        test.step(idle);
        test.step(idle);
        assert_eq!(test.keys.baseline, None);
        test.step(idle);
        assert_eq!(test.keys.baseline, Some(f64::from(idle)));
    }

    #[test]
    fn clipped_idle_releases_ok_and_leaves_the_baseline_unchanged() {
        // Exercise both an idle level that would qualify for a baseline reset
        // and one close enough to the rail for a slow update.
        for idle in [raw(1649.), ADC_MAX - 5] {
            let mut test = Test::new();
            test.settle(idle);
            test.settle(raw(681.));
            assert_eq!(test.keys.confirmed, State::Func);
            assert_eq!(test.step(ADC_MAX), State::Func);
            assert_eq!(test.step(ADC_MAX), State::Idle);
            test.settle(ADC_MAX);
            assert_eq!(test.keys.baseline, Some(f64::from(idle)));
            test.settle(raw(1408.));
            assert_eq!(test.keys.confirmed, State::Plus);
        }
    }

    #[test]
    fn needs_two_samples_to_confirm() {
        let mut test = Test::new();
        let idle = raw(1649.);
        let func = raw(681.);
        test.settle(idle);
        assert_eq!(test.step(func), State::Idle);
        assert_eq!(test.step(idle), State::Idle);
        assert_eq!(test.step(func), State::Idle);
        assert_eq!(test.step(func), State::Func);
    }

    /// Drive the gesture layer with confirmed states, one per poll.
    struct Ladder {
        gestures: Gestures,
        time: Instant,
        events: Vec<Event>,
    }

    impl Ladder {
        fn new() -> Self {
            Self {
                gestures: Gestures::default(),
                time: Instant::now(),
                events: Vec::new(),
            }
        }

        fn hold(&mut self, state: State, duration: Duration) -> &mut Self {
            let polls = (duration.as_millis() / POLL.as_millis()).max(1);
            for _ in 0..polls {
                self.time += POLL;
                let events = self.gestures.step(state, self.time);
                self.events.extend(events);
            }
            self
        }

        fn take(&mut self) -> Vec<Event> {
            std::mem::take(&mut self.events)
        }
    }

    const MS: fn(u64) -> Duration = Duration::from_millis;

    #[test]
    fn arrow_steps_after_the_chord_window_and_repeats_while_held() {
        let mut l = Ladder::new();
        l.hold(State::Idle, MS(100)).hold(State::Plus, MS(40));
        assert_eq!(l.take(), [Event::Begin]);
        l.hold(State::Plus, MS(40));
        assert_eq!(l.take(), [Event::Nav(Nav::Up, false)]);
        // Repeats start 400 ms after the press, then every 120 ms.
        l.hold(State::Plus, MS(740));
        let repeats = l.take();
        assert_eq!(repeats, [Event::Nav(Nav::Up, true); 4]);
        l.hold(State::Idle, MS(20));
        assert_eq!(l.take(), [Event::End]);
    }

    #[test]
    fn a_tap_shorter_than_the_window_still_steps() {
        let mut l = Ladder::new();
        l.hold(State::Minus, MS(20)).hold(State::Idle, MS(20));
        assert_eq!(
            l.take(),
            [Event::Begin, Event::Nav(Nav::Down, false), Event::End]
        );
    }

    #[test]
    fn ok_short_long_and_back_hint() {
        let mut l = Ladder::new();
        l.hold(State::Func, MS(300)).hold(State::Idle, MS(20));
        assert_eq!(
            l.take(),
            [Event::Begin, Event::Nav(Nav::Ok, false), Event::End]
        );
        l.hold(State::Func, MS(700));
        assert_eq!(l.take(), [Event::Begin]);
        l.hold(State::Func, MS(20));
        assert_eq!(l.take(), [Event::BackHint]);
        l.hold(State::Func, MS(1000)).hold(State::Idle, MS(20));
        assert_eq!(l.take(), [Event::Nav(Nav::Back, false), Event::End]);
    }

    #[test]
    fn ok_with_arrows_steps_brightness_and_cancels_ok() {
        let mut l = Ladder::new();
        l.hold(State::Func, MS(100)).hold(State::PlusFunc, MS(20));
        assert_eq!(l.take(), [Event::Begin, Event::Brightness(1)]);
        // First repeat after 400 ms, then every 300 ms.
        l.hold(State::PlusFunc, MS(1000));
        assert_eq!(l.take(), [Event::Brightness(1); 3]);
        l.hold(State::Func, MS(100)).hold(State::MinusFunc, MS(20));
        assert_eq!(l.take(), [Event::Brightness(-1)]);
        // Even after a long hold, releasing OK runs neither ok nor back.
        l.hold(State::Func, MS(1500)).hold(State::Idle, MS(20));
        assert_eq!(l.take(), [Event::End]);
        // OK released before the arrow: wait for full release.
        l.hold(State::MinusFunc, MS(20))
            .hold(State::Minus, MS(500))
            .hold(State::Idle, MS(20));
        assert_eq!(l.take(), [Event::Begin, Event::Brightness(-1), Event::End]);
    }

    #[test]
    fn chord_tap_hold_and_partial_release() {
        let mut l = Ladder::new();
        // The second key joins within the window: no step.
        l.hold(State::Plus, MS(40))
            .hold(State::Both, MS(500))
            .hold(State::Idle, MS(20));
        assert_eq!(
            l.take(),
            [
                Event::Begin,
                Event::ChordArming,
                Event::ChordTap,
                Event::ChordEnd,
                Event::End
            ]
        );
        l.hold(State::Both, MS(2000));
        assert_eq!(l.take(), [Event::Begin, Event::ChordArming]);
        l.hold(State::Both, MS(20));
        assert_eq!(l.take(), [Event::ChordHold]);
        l.hold(State::Both, MS(5000)).hold(State::Idle, MS(20));
        assert_eq!(l.take(), [Event::ChordEnd, Event::End]);
        // Releasing one key first ends the chord; the remaining key is not a new step.
        l.hold(State::Both, MS(300))
            .hold(State::Minus, MS(600))
            .hold(State::Idle, MS(20));
        assert_eq!(
            l.take(),
            [
                Event::Begin,
                Event::ChordArming,
                Event::ChordTap,
                Event::ChordEnd,
                Event::End
            ]
        );
    }

    #[test]
    fn invalid_input_and_read_failure_cancel() {
        let mut l = Ladder::new();
        l.hold(State::Func, MS(200))
            .hold(State::Invalid, MS(20))
            .hold(State::Idle, MS(20));
        assert_eq!(l.take(), [Event::Begin, Event::End]);
        l.hold(State::Both, MS(500)).hold(State::Invalid, MS(20));
        assert_eq!(
            l.take(),
            [Event::Begin, Event::ChordArming, Event::ChordEnd]
        );
        l.hold(State::Idle, MS(20));
        assert_eq!(l.take(), [Event::End]);
        l.hold(State::Both, MS(500));
        l.take();
        let mut out = Vec::new();
        l.gestures.reset(&mut out);
        assert_eq!(out, [Event::ChordEnd, Event::End]);
        assert_eq!(l.gestures.gesture, Gesture::Idle);
    }

    #[test]
    fn brightness_steps_stay_on_tens_between_10_and_100() {
        assert_eq!(brightness_step(70, 1), 80);
        assert_eq!(brightness_step(75, 1), 80);
        assert_eq!(brightness_step(100, 1), 100);
        assert_eq!(brightness_step(75, -1), 70);
        assert_eq!(brightness_step(70, -1), 60);
        assert_eq!(brightness_step(10, -1), 10);
        assert_eq!(brightness_step(0, -1), 10);
    }
}
