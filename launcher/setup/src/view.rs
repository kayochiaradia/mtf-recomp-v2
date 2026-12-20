//! Localized widget data for the current page. The window and approval pictures share these controls.
//! doc: docs/dev/reference/setup-program.md#state-machine
use crate::{
    messages::{fill, problem, step, text},
    model::{Model, Page},
    options::Options,
};
use mtf_launcher_core::texts::{Texts, languages};
#[derive(Debug)]
pub struct Button {
    pub id: &'static str,
    pub text: String,
    pub on: bool,
}
#[derive(Debug)]
pub struct Row {
    pub kind: &'static str,
    pub text: String,
}
#[derive(Debug)]
pub struct Offer {
    pub id: String,
    pub name: String,
    pub caption: String,
    pub license: String,
    pub url: String,
    pub files: String,
    pub checked: bool,
}
#[derive(Debug)]
pub struct Snapshot {
    pub page: &'static str,
    pub title: String,
    pub brand: String,
    pub app: String,
    pub rows: Vec<Row>,
    pub buttons: Vec<Button>,
    pub nav: Vec<(&'static str, String)>,
    pub offers: Vec<Offer>,
    pub lang: String,
    pub languages: Vec<(&'static str, String)>,
    pub language_label: String,
    pub drop: String,
    pub file: String,
    pub folder: String,
    pub details_label: String,
    pub details: String,
    pub log: String,
    pub busy: bool,
    pub fraction: f32,
}

fn clock(s: u64) -> String {
    format!("{}:{:02}", s / 60, s % 60)
}
pub fn snapshot(m: &Model, o: &Options, t: &Texts) -> Snapshot {
    let label = |k: &str| text(t, k);
    let page = match m.page {
        Page::Welcome => "welcome",
        Page::Copy => "copy",
        Page::Location => "location",
        Page::Engines => "engines",
        Page::Progress => "progress",
        Page::Confirm => "confirm",
        Page::Done => "done",
        Page::Failed => "failed",
    };
    let busy = m.work.is_some();
    let mut rows = vec![];
    let mut buttons = vec![];
    let mut button = |id: &'static str, key: &str, on: bool| buttons.push(Button { id, text: label(key), on });
    let mut row = |kind: &'static str, s: String| rows.push(Row { kind, text: s });
    let gib = |v: u64| format!("{:.1}", v as f64 / (1u64 << 30) as f64);
    match m.page {
        Page::Welcome => {
            row("body", label("intro"));
            if let Some((need, _)) = m.space {
                row(
                    "metric",
                    fill(t, "estimate", &[("min", &format!("{:.0}", (m.seconds / 60.).ceil())), ("gb", &gib(need))]),
                );
            }
            button("next", "next", m.checked && !busy);
        }
        Page::Copy => {
            if let Some(p) = &o.game {
                row("path", p.display().to_string());
            }
            if m.checked {
                row("success", label("verified"));
            }
            button("back", "back", !busy);
            button("next", "next", m.checked && !busy);
        }
        Page::Location => {
            row("path", o.install.display().to_string());
            if let Some((need, free)) = m.space {
                row("metric", fill(t, "space", &[("free", &gib(free)), ("need", &gib(need))]));
            }
            button("back", "back", !busy);
            button("next", if m.repair { "repair" } else { "next" }, m.checked && !busy);
        }
        Page::Engines => {
            button("back", "back", true);
            button("next", if m.repair { "repair" } else { "install" }, true);
        }
        Page::Progress => {
            row("body", step(t, &m.step));
            if let Some((a, b)) = m.counts {
                row("metric", format!("{a} / {b}"));
            }
            row("time", fill(t, "elapsed", &[("time", &clock(m.elapsed))]));
            if let Some(s) = m.remaining {
                row("time", fill(t, "remaining", &[("time", &clock(s))]));
            }
            button("cancel", "cancel", true);
        }
        Page::Confirm => {
            row("body", label("confirm"));
            button("resume", "back", true);
            button("stop", "cancel", true);
        }
        Page::Done => {
            row("path", o.install.display().to_string());
            button("open", "open", true);
            button("play", "play", true);
        }
        Page::Failed => {
            button("clipboard", "clipboard", true);
            button("next", "retry", true);
        }
    }
    if busy && matches!(m.page, Page::Welcome | Page::Copy | Page::Location) {
        row("time", label("busy"));
    }
    if let Some(issue) = &m.issue {
        row("error", problem(t, issue));
    }
    if m.stalled {
        row("error", label("stalled"));
    }
    if (m.stalled || m.page == Page::Failed) && !m.log.as_os_str().is_empty() {
        row("path", m.log.display().to_string());
    }
    if !m.warnings.is_empty() {
        row("subhead", label("warnings"));
        for (code, subject) in &m.warnings {
            let why = problem(t, code);
            row("warning", if subject.is_empty() { why } else { format!("{subject} · {why}") });
        }
    }
    let offers: Vec<_> = m
        .offers
        .values()
        .map(|offer| {
            let size = format!("{:.1}", offer.total_bytes as f64 / 1048576.);
            let name = if offer.engine == "xess" { "XeSS".to_owned() } else { offer.engine.to_uppercase() };
            let caption = fill(t, "accept", &[("license", &offer.license), ("engine", &name), ("size", &size)]);
            let names: Vec<_> = offer.files.iter().map(|file| file.name.as_str()).collect();
            Offer {
                id: offer.engine.clone(),
                name,
                caption,
                license: offer.license.clone(),
                url: offer.license_url.clone(),
                files: names.join("\n"),
                checked: m.accepted.contains(&offer.engine),
            }
        })
        .collect();
    let names: Vec<_> = languages().map(|c| (c, t.get(&format!("language.{c}")))).collect();
    let nav: Vec<_> = ["welcome", "copy", "location", "engines", "progress"]
        .into_iter()
        .filter(|k| *k != "engines" || !m.offers.is_empty() || page == "engines")
        .map(|k| (k, label(k)))
        .collect();
    Snapshot {
        page,
        title: label(if page == "confirm" {
            "cancel"
        } else if page == "location" && m.repair {
            "repair"
        } else {
            page
        }),
        brand: t.get("launcher.title"),
        app: label("welcome"),
        rows,
        buttons,
        nav,
        offers,
        lang: t.language.to_string(),
        languages: names,
        language_label: label("language"),
        drop: label("drop"),
        file: label("file"),
        folder: label("folder"),
        details_label: label("details"),
        details: m.details.iter().cloned().collect::<Vec<_>>().join("\n"),
        log: m.log.display().to_string(),
        busy,
        fraction: m.overall as f32,
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::demo;
    use std::path::Path;
    #[test]
    fn approval_states_have_localized_controls_actions_and_refusals() {
        let o = Options::parse([], Path::new("MTF Recomp"), None).unwrap();
        for lang in ["en", "pt-BR"] {
            let t = Texts::setup(lang);
            for &id in demo::STATES {
                let v = snapshot(&demo::model(id).unwrap(), &o, &t);
                assert!(!format!("{v:?}").contains("launcher.setup."), "{id}/{lang}");
                assert!(!v.buttons.is_empty());
                if id.starts_with("copy-") && id != "copy-ok" {
                    assert_eq!(v.rows.last().unwrap().text, problem(&t, id));
                    assert!(!v.buttons[1].on);
                }
                if id == "engines" {
                    let names: Vec<_> = v.offers.iter().map(|item| item.name.as_str()).collect();
                    assert_eq!(names, ["DLSS", "FSR", "XeSS"]);
                    assert!(v.offers.iter().all(|item| !item.checked));
                }
            }
        }
    }
}
