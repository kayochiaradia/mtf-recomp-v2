//! The player's settings as the launcher's window shows and changes them: the rows made from the runtime's table
//! ([`crate::rows`]) over the game's own `settings.toml`. The rules are the runtime's (`cfg_store.c`, `cfg_menu.c`):
//! only values that differ from their defaults are written, a value the game would refuse counts as the default, and
//! FXAA and SMAA exclude each other. The launcher writes only while no game runs, since a running game owns the file.
//! doc: docs/dev/reference/launcher.md#the-settings

use std::collections::HashMap;
use std::path::{Path, PathBuf};

use crate::facts::Facts;
use crate::rows::{ALIASES, ROWS};
use crate::toml_lines::{Document, Value};

pub const FILE: &str = "settings.toml";
/// The runtime reads no larger file (`cfg_store.c`): the launcher leaves such a file alone too.
const MAX_BYTES: u64 = 1 << 20;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Type {
    Bool,
    Int,
    Str,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Toggle,
    Choice,
    /// `unit` is a text key, or empty.
    Slider {
        lo: i64,
        hi: i64,
        step: i64,
        unit: &'static str,
    },
}
#[derive(Debug)]
pub struct Choice {
    pub value: &'static str,
    /// A text key.
    pub label: &'static str,
    /// The capability this PC must have, or empty.
    pub needs: &'static str,
}
/// When a row is shown: every one of its rules must hold.
#[derive(Debug)]
pub enum Rule {
    Has(&'static str),
    Is(&'static str, &'static [&'static str]),
    IsNot(&'static str, &'static [&'static str]),
}
#[derive(Debug)]
pub struct Row {
    pub key: &'static str,
    pub page: &'static str,
    pub section: &'static str,
    pub label: &'static str,
    pub help: &'static str,
    pub kind: Kind,
    pub ty: Type,
    pub default: &'static str,
    pub min: i64,
    pub max: i64,
    pub choices: &'static [Choice],
    /// Only the choices are values.
    pub strict: bool,
    /// The list of this PC's values that follow the choices (facts.rs); "": none.
    pub list: &'static str,
    pub rules: &'static [Rule],
}
#[derive(Debug)]
pub struct Section {
    pub id: &'static str,
    pub label: &'static str,
}
#[derive(Debug)]
pub struct Page {
    pub id: &'static str,
    pub label: &'static str,
    /// A text key shown at the top, or empty.
    pub notice: &'static str,
    pub sections: &'static [Section],
}
/// An old name of a setting: each old value read as one of the setting that replaced it.
#[derive(Debug)]
pub struct Alias {
    pub key: &'static str,
    pub ty: Type,
    pub to: &'static str,
    pub values: &'static [(&'static str, &'static str)],
}

/// The words of a value the window offers.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Label {
    Key(&'static str),
    Text(String),
}

pub fn row(key: &str) -> Option<&'static Row> {
    ROWS.iter().find(|r| r.key == key)
}

impl Row {
    /// The value as the game reads it (a bool is "0" or "1"), or None when it would refuse it.
    fn read(&self, value: &Value) -> Option<String> {
        let v = plain(self.ty, value)?;
        self.accepts(&v).then_some(v)
    }

    fn accepts(&self, v: &str) -> bool {
        let fits = match self.ty {
            Type::Bool => matches!(v, "0" | "1"),
            Type::Int => v.parse().is_ok_and(|n: i64| (self.min..=self.max).contains(&n) && self.on_a_step(n)),
            Type::Str => !v.is_empty(),
        };
        fits && (!self.strict || self.choices.iter().any(|c| c.value == v))
    }

    fn on_a_step(&self, n: i64) -> bool {
        match self.kind {
            Kind::Slider { lo, hi, step, .. } => (lo..=hi).contains(&n) && (n - lo) % step.max(1) == 0,
            _ => true,
        }
    }

    fn write(&self, v: &str) -> Value {
        match self.ty {
            Type::Bool => Value::Bool(v != "0"),
            Type::Int => v.parse().map_or_else(|_| Value::Text(v.into()), Value::Int),
            Type::Str => Value::Text(v.into()),
        }
    }
}

fn plain(ty: Type, value: &Value) -> Option<String> {
    match (ty, value) {
        // an int that was a bool in older files (settings.md#old-types)
        (Type::Bool | Type::Int, Value::Bool(b)) => Some(i64::from(*b).to_string()),
        (Type::Int, Value::Int(n)) => Some(n.to_string()),
        (Type::Str, Value::Text(s)) => Some(s.clone()),
        _ => None,
    }
}

pub struct Settings {
    path: PathBuf,
    document: Document,
    saved: HashMap<&'static str, String>,
    /// Why the file is left alone: it is there but could not be read.
    unreadable: Option<String>,
}

impl Settings {
    pub fn load(config_dir: &Path) -> Settings {
        let path = config_dir.join(FILE);
        let (text, unreadable) = match read(&path) {
            Ok(text) => (text, None),
            Err(e) => (String::new(), Some(e)),
        };
        let document = Document::parse(&text);
        let mut saved = HashMap::new();
        for (key, value) in document.entries() {
            if let Some(r) = row(key) {
                match r.read(value) {
                    Some(v) => saved.insert(r.key, v),
                    None => saved.remove(r.key),
                };
            } else if let Some(a) = ALIASES.iter().find(|a| a.key == key)
                && let (Some(old), Some(r)) = (plain(a.ty, value), row(a.to))
                && let Some((_, new)) = a.values.iter().find(|(from, _)| *from == old)
            {
                saved.insert(r.key, new.to_string());
            }
        }
        let mut settings = Settings { path, document, saved, unreadable };
        // a file from before the two excluded each other: SMAA wins, as in the runtime
        if settings.value("fxaa") == "1" && smaa_on(settings.value("smaa")) {
            settings.saved.insert("fxaa", "0".into());
        }
        settings
    }

    /// The value the next start has.
    pub fn value(&self, key: &str) -> &str {
        self.saved.get(key).map(String::as_str).or_else(|| row(key).map(|r| r.default)).unwrap_or_default()
    }

    /// The value as the game's menu shows it here: one this PC lacks is shown as the row's first (what the run does).
    pub fn shown<'a>(&'a self, row: &'a Row, facts: &Facts) -> &'a str {
        let v = self.value(row.key);
        match row.choices.iter().find(|c| c.value == v) {
            Some(c) if !c.needs.is_empty() && !facts.has(c.needs) => row.choices.first().map_or(v, |c| c.value),
            _ => v,
        }
    }

    pub fn visible(&self, r: &Row, facts: &Facts) -> bool {
        let is = |key: &str, values: &[&str]| row(key).is_some_and(|r| values.contains(&self.shown(r, facts)));
        r.rules.iter().all(|rule| match rule {
            Rule::Has(capability) => facts.has(capability),
            Rule::Is(key, values) => is(key, values),
            Rule::IsNot(key, values) => !is(key, values),
        })
    }

    /// The values the window offers for a choice row, the one in the file among them.
    pub fn offered(&self, row: &Row, facts: &Facts) -> Vec<(String, Label)> {
        let mut out: Vec<(String, Label)> = row
            .choices
            .iter()
            .filter(|c| c.needs.is_empty() || facts.has(c.needs))
            .map(|c| (c.value.to_string(), Label::Key(c.label)))
            .collect();
        out.extend(facts.list(row.list).map(|(value, name)| (value.clone(), Label::Text(name.clone()))));
        let now = self.shown(row, facts);
        if !out.iter().any(|(v, _)| v == now) {
            out.push((now.into(), Label::Text(now.into())));
        }
        out
    }

    /// Made-up values that belong to no file, for the documents' pictures.
    pub fn demo(values: &[(&'static str, &str)]) -> Settings {
        let mut s = Settings::load(Path::new("no such folder"));
        for (key, value) in values {
            s.set_by_key(key, value);
        }
        s
    }

    pub fn changed(&self, row: &Row) -> bool {
        self.value(row.key) != row.default
    }

    /// Changes settings and saves the file; on an error nothing has changed and the words say why.
    pub fn choose(&mut self, changes: &[(&'static str, &str)]) -> Result<(), String> {
        // the file as it is now: the game's menu may have written it since
        let config = self.path.parent().map(Path::to_path_buf).unwrap_or_default();
        let mut next = Settings::load(&config);
        if let Some(why) = &next.unreadable {
            return Err(why.clone());
        }
        for (key, value) in changes {
            let Some(r) = row(key).filter(|r| r.accepts(value)) else {
                return Err(format!("{key} = {value}"));
            };
            next.set(r, value);
            match *key {
                "fxaa" if *value != "0" => next.set_by_key("smaa", "off"),
                "smaa" if smaa_on(value) => next.set_by_key("fxaa", "0"),
                _ => (),
            }
        }
        let text = next.compose();
        write(&next.path, &text).map_err(|e| format!("{}: {e}", next.path.display()))?;
        *self = next;
        Ok(())
    }

    fn set_by_key(&mut self, key: &str, value: &str) {
        if let Some(r) = row(key) {
            self.set(r, value);
        }
    }

    fn set(&mut self, r: &Row, value: &str) {
        if value == r.default {
            self.saved.remove(r.key);
        } else {
            self.saved.insert(r.key, value.into());
        }
    }

    /// The file with every setting's line as it is now; lines that are none of the launcher's settings are kept.
    fn compose(&mut self) -> String {
        for alias in ALIASES {
            self.document.remove(alias.key);
        }
        for r in ROWS {
            match self.saved.get(r.key) {
                Some(v) => self.document.set(r.key, &r.write(v)),
                None => self.document.remove(r.key),
            }
        }
        self.document.text()
    }
}

fn smaa_on(value: &str) -> bool {
    matches!(value, "low" | "medium" | "high")
}

fn read(path: &Path) -> Result<String, String> {
    let why = |e: &dyn std::fmt::Display| format!("{}: {e}", path.display());
    match std::fs::metadata(path) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(String::new()),
        Ok(m) if m.len() > MAX_BYTES => return Err(why(&"> 1 MiB")),
        _ => (),
    }
    std::fs::read_to_string(path).map_err(|e| why(&e))
}

/// Replaces the file whole: a power cut leaves the old one or the new one.
fn write(path: &Path, text: &str) -> std::io::Result<()> {
    use std::io::Write;
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir)?;
    }
    let temp = path.with_extension(format!("toml.{}", std::process::id()));
    let written = std::fs::File::create(&temp).and_then(|mut f| {
        f.write_all(text.as_bytes())?;
        f.sync_all()
    });
    written.and_then(|()| std::fs::rename(&temp, path)).inspect_err(|_| {
        let _ = std::fs::remove_file(&temp);
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::rows::PAGES;

    fn folder(name: &str, text: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("mtf-settings-{name}-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join(FILE), text).unwrap();
        dir
    }
    fn text(dir: &Path) -> String {
        std::fs::read_to_string(dir.join(FILE)).unwrap()
    }
    fn dlss() -> Facts {
        Facts::parse("facts\t1\ncapability\tdlss\t1\ncapability\tseveral-gpus\t1\ngpus\t0\tCard A\ngpus\t1\tCard B\n")
    }

    #[test]
    fn a_change_keeps_every_other_line_and_writes_no_default() {
        let dir = folder(
            "keep",
            "# mine\nfullscreen = true\nunknown = 7 # kept\nframe-rate-cap = 30\n\n[table]\nfullscreen = false\n",
        );
        let mut s = Settings::load(&dir);
        assert_eq!((s.value("fullscreen"), s.value("frame-rate-cap")), ("1", "30"));
        s.choose(&[("frame-rate-cap", "120"), ("upscaler", "off")]).unwrap();
        assert_eq!(
            text(&dir),
            "# mine\nfullscreen = true\nunknown = 7 # kept\nframe-rate-cap = 120\nupscaler = \"off\"\n\n[table]\nfullscreen = false\n"
        );
        s.choose(&[("fullscreen", row("fullscreen").unwrap().default)]).unwrap();
        assert!(!text(&dir).contains("fullscreen = true"));
        assert!(!s.changed(row("fullscreen").unwrap()));
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_change_the_game_made_meanwhile_is_not_lost() {
        let dir = folder("meanwhile", "");
        let mut s = Settings::load(&dir);
        std::fs::write(dir.join(FILE), "volume = 50\n").unwrap();
        s.choose(&[("frame-rate-cap", "120")]).unwrap();
        assert_eq!(s.value("volume"), "50");
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_value_the_game_refuses_is_the_default_and_none_is_written() {
        let dir = folder("bad", "volume = 33\nfullscreen = \"yes\"\nupscaler = \"\"\n");
        let mut s = Settings::load(&dir);
        for key in ["volume", "fullscreen", "upscaler"] {
            assert_eq!(s.value(key), row(key).unwrap().default, "{key}");
        }
        assert!(s.choose(&[("volume", "101")]).is_err());
        assert!(s.choose(&[("no-such", "1")]).is_err());
        assert!(text(&dir).starts_with("volume = 33"), "a refused change writes nothing");
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn old_names_are_read_and_replaced() {
        let dir = folder("old", "vsync = false\nvk-view-provider = \"fsr\"\n");
        let mut s = Settings::load(&dir);
        assert_eq!((s.value("present-mode"), s.value("upscaler")), ("mailbox", "fsr"));
        s.choose(&[("volume", "50")]).unwrap();
        let now = text(&dir);
        assert!(!now.contains("vsync") && !now.contains("vk-view-provider"), "{now}");
        assert_eq!(Settings::load(&dir).value("upscaler"), "fsr");
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn fxaa_and_smaa_exclude_each_other() {
        let dir = folder("aa", "fxaa = true\nsmaa = \"high\"\n");
        let mut s = Settings::load(&dir);
        assert_eq!((s.value("fxaa"), s.value("smaa")), ("0", "high"));
        s.choose(&[("fxaa", "1")]).unwrap();
        assert_eq!((s.value("fxaa"), s.value("smaa")), ("1", "off"));
        s.choose(&[("smaa", "low")]).unwrap();
        assert_eq!((s.value("fxaa"), s.value("smaa")), ("0", "low"));
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_file_that_cannot_be_read_is_never_replaced() {
        let dir = folder("folder", "");
        std::fs::remove_file(dir.join(FILE)).unwrap();
        std::fs::create_dir(dir.join(FILE)).unwrap();
        let mut s = Settings::load(&dir);
        assert!(s.choose(&[("volume", "50")]).is_err());
        assert!(dir.join(FILE).is_dir());
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn what_this_pc_lacks_is_not_offered() {
        let dir = folder("facts", "upscaler = \"dlss\"\n");
        let s = Settings::load(&dir);
        let (upscaler, quality, gpu) =
            (row("upscaler").unwrap(), row("upscale-quality").unwrap(), row("vk-device").unwrap());
        let none = Facts::default();
        assert_eq!(s.shown(upscaler, &none), "game");
        assert!(!s.offered(upscaler, &none).iter().any(|(v, _)| v == "dlss"));
        assert!(!s.visible(quality, &none) && !s.visible(gpu, &none));
        assert_eq!(s.shown(upscaler, &dlss()), "dlss");
        assert!(s.visible(quality, &dlss()) && s.visible(gpu, &dlss()));
        assert!(s.offered(gpu, &dlss()).contains(&("1".into(), Label::Text("Card B".into()))));
        std::fs::remove_dir_all(dir).unwrap();
    }

    /// The table's own consistency, on the rows the window draws.
    #[test]
    fn every_row_has_a_place_and_a_valid_default() {
        for r in ROWS {
            assert!(PAGES.iter().any(|p| p.id == r.page && p.sections.iter().any(|s| s.id == r.section)), "{}", r.key);
            assert!(r.accepts(r.default), "{}: {}", r.key, r.default);
            assert!(r.kind != Kind::Choice || !r.choices.is_empty(), "{}", r.key);
            for c in r.choices {
                assert!(r.accepts(c.value), "{}: {}", r.key, c.value);
            }
        }
    }

    #[test]
    fn a_choice_this_pc_lacks_stays_in_the_file_when_another_setting_changes() {
        let dir = std::env::temp_dir().join(format!("mtf-settings-lacked-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let file = dir.join("settings.toml");
        std::fs::write(&file, "upscaler = \"auto\"\nframe-rate-cap = 30\n").unwrap();
        Settings::load(&dir).choose(&[("fullscreen", "1")]).unwrap();
        let text = std::fs::read_to_string(&file).unwrap();
        assert!(text.contains("upscaler = \"auto\"") && text.contains("frame-rate-cap = 30"), "{text}");
        std::fs::remove_dir_all(dir).unwrap();
    }
}
