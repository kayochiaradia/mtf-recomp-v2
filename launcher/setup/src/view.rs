//! Localized widget data for the current page. The window and approval pictures share these controls.
//! doc: docs/dev/reference/setup-program.md#state-machine
use crate::{
    messages::{fill, problem, step, text},
    model::{Check, Model, Page, Work},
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
/// One choice of the first page: its name and what is known of it.
#[derive(Debug)]
pub struct Section {
    pub title: String,
    pub rows: Vec<Row>,
}
#[derive(Debug)]
pub struct Tick {
    pub id: &'static str,
    pub text: String,
    pub on: bool,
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
    pub copy: Section,
    pub place: Section,
    pub ticks: Vec<Tick>,
    pub lang: String,
    pub languages: Vec<(&'static str, String)>,
    pub language_label: String,
    pub drop: String,
    pub file: String,
    pub folder: String,
    pub details_label: String,
    pub details: String,
    pub log: String,
    /// The paths cannot be changed now.
    pub busy: bool,
    pub fraction: f32,
}

fn clock(s: u64) -> String {
    format!("{}:{:02}", s / 60, s % 60)
}
/// The result of the runner's check of a path, in the order the page shows it.
fn checked(t: &Texts, rows: &mut Vec<Row>, check: &Check, busy: bool) {
    if busy {
        rows.push(Row { kind: "time", text: text(t, "busy") });
    }
    if let Some(issue) = &check.issue {
        rows.push(Row { kind: "error", text: problem(t, issue) });
    }
}
fn copy(m: &Model, o: &Options, t: &Texts) -> Section {
    let mut rows = vec![];
    if m.work == Some(Work::Search) {
        rows.push(Row { kind: "time", text: text(t, "search") });
    } else if let Some(p) = &o.game {
        rows.push(Row { kind: "path", text: p.display().to_string() });
    }
    if m.copy.ok {
        let key = if m.found { "found" } else { "verified" };
        rows.push(Row { kind: "success", text: text(t, key) });
    }
    checked(t, &mut rows, &m.copy, m.work == Some(Work::Copy));
    if !m.copy.ok && m.work != Some(Work::Copy) {
        rows.push(Row { kind: "time", text: text(t, "drop") });
    }
    Section { title: text(t, "copy"), rows }
}
fn place(m: &Model, o: &Options, t: &Texts) -> Section {
    let mut rows = vec![Row { kind: "path", text: o.install.display().to_string() }];
    if let Some((need, free)) = m.space {
        rows.push(Row { kind: "time", text: fill(t, "space", &[("free", &gib(free)), ("need", &gib(need))]) });
    }
    checked(t, &mut rows, &m.location, m.work == Some(Work::Location));
    Section { title: text(t, "location"), rows }
}
fn gib(bytes: u64) -> String {
    format!("{:.1}", bytes as f64 / (1u64 << 30) as f64)
}
pub fn snapshot(m: &Model, o: &Options, t: &Texts) -> Snapshot {
    let label = |k: &str| text(t, k);
    let page = match m.page {
        Page::Prepare => "prepare",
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
    match m.page {
        Page::Prepare => {
            row("body", label("intro"));
            if let Some((need, _)) = m.space.filter(|_| m.seconds > 0.) {
                row(
                    "metric",
                    fill(t, "estimate", &[("min", &format!("{:.0}", (m.seconds / 60.).ceil())), ("gb", &gib(need))]),
                );
            }
            let install = if m.offers.is_empty() { "install" } else { "next" };
            button("next", if m.repair { "repair" } else { install }, m.ready());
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
    if m.work == Some(Work::Welcome) && m.page == Page::Prepare {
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
    let nav: Vec<_> = ["prepare", "engines", "progress"]
        .into_iter()
        .filter(|k| *k != "engines" || !m.offers.is_empty() || page == "engines")
        .map(|k| (k, label(if k == "prepare" { "welcome" } else { k })))
        .collect();
    Snapshot {
        page,
        title: label(if page == "confirm" {
            "cancel"
        } else if page == "prepare" && m.repair {
            "repair"
        } else if page == "prepare" {
            "welcome"
        } else {
            page
        }),
        brand: t.get("launcher.title"),
        app: label("welcome"),
        rows,
        buttons,
        nav,
        offers,
        copy: copy(m, o, t),
        place: place(m, o, t),
        ticks: [
            ("shortcut-desktop", Some(m.shortcuts.desktop)),
            ("shortcut-menu", Some(m.shortcuts.menu)),
            ("firewall", m.firewall),
        ]
        .into_iter()
        .filter_map(|(id, on)| Some(Tick { id, text: label(id), on: on? }))
        .collect(),
        lang: t.language.to_string(),
        languages: names,
        language_label: label("language"),
        drop: label("drop"),
        file: label("file"),
        folder: label("folder"),
        details_label: label("details"),
        details: m.details.iter().cloned().collect::<Vec<_>>().join("\n"),
        log: m.log.display().to_string(),
        busy: busy && m.work != Some(Work::Search),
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
                    assert!(v.copy.rows.iter().any(|r| r.text == problem(&t, id)));
                    assert!(!v.buttons[0].on);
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
