//! Synthetic approval fixtures. Demo mode never starts the runner or the launcher.
//! doc: docs/dev/reference/setup-program.md#approval-pictures
use crate::{
    engine::Failure,
    model::{Check, Model, Page, Work},
    protocol::License,
};
use std::path::PathBuf;

pub const STATES: &[&str] = &[
    "welcome",
    "searching",
    "copy-ok",
    "copy-not-found",
    "copy-encrypted",
    "copy-wrong-game",
    "copy-wrong-version",
    "copy-incomplete",
    "copy-damaged",
    "copy-moved",
    "location-space",
    "engines",
    "progress",
    "progress-warning",
    "cancel",
    "done",
    "done-warning",
    "failed",
];

pub fn model(state: &str) -> Result<Model, Failure> {
    if !STATES.contains(&state) {
        return Err(Failure::new("usage", STATES.join(", "), 110));
    }
    let mut m = Model::default();
    m.usable = true;
    m.copy.ok = true;
    m.location.ok = true;
    m.found = true;
    m.firewall = Some(false); // the pictures are Windows'
    m.seconds = 720.;
    m.space = Some((4 << 30, 32 << 30));
    let data: serde_json::Value = serde_json::from_str(include_str!("../../../assets/vendor-runtimes.json"))
        .map_err(|e| Failure::new("protocol", e, 112))?;
    for row in data["runtimes"].as_array().into_iter().flatten().filter(|v| v["platform"] == "windows-x86_64") {
        let mut question = row.clone();
        let files: Vec<_> = row["files"].as_array().into_iter().flatten().filter(|v| v["planned"] != true).collect();
        question["files"] = serde_json::json!(files);
        question["total_bytes"] = files.iter().filter_map(|f| f["bytes"].as_u64()).sum::<u64>().into();
        question["license_sha256"] = "demo".into();
        let l: License = serde_json::from_value(question).map_err(|e| Failure::new("protocol", e, 112))?;
        m.offers.insert(l.engine.clone(), l);
    }
    m.page = match state {
        "welcome" | "searching" => {
            m.copy.ok = false;
            m.location.ok = false;
            m.work = (state == "searching").then_some(Work::Search);
            Page::Prepare
        }
        "copy-ok" => Page::Prepare,
        s if s.starts_with("copy-") => {
            m.copy = Check { ok: false, issue: Some(s.into()) };
            m.location.ok = false;
            Page::Prepare
        }
        "location-space" => {
            m.location = Check { ok: false, issue: Some("disk-space".into()) };
            m.space = Some((4 << 30, 2 << 30));
            Page::Prepare
        }
        "engines" => Page::Engines,
        "done" | "done-warning" => Page::Done,
        "failed" => {
            m.issue = Some("translate-failed".into());
            m.retry_work = Work::Install;
            m.retry_step = Some("shader-translate".into());
            Page::Failed
        }
        "cancel" => Page::Confirm,
        _ => Page::Progress,
    };
    if matches!(m.page, Page::Progress | Page::Confirm | Page::Failed | Page::Done) {
        m.step = "shader-translate".into();
        m.overall = 0.62;
        m.counts = Some((2400, 6000));
        m.elapsed = 273;
        m.remaining = Some(167);
        m.log = PathBuf::from("logs/setup-demo.log");
        if matches!(m.page, Page::Progress | Page::Confirm) {
            m.work = Some(Work::Install);
        }
    }
    if state.ends_with("warning") {
        m.warnings.push(if state == "done-warning" {
            ("vendor-network".into(), "DLSS".into())
        } else {
            ("memory-low".into(), String::new())
        });
    }
    Ok(m)
}
