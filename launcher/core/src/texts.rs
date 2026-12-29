//! The launcher's texts, in the player's language: its own `launcher.*` keys of `assets/strings/<language>.json`, the
//! files the settings menu and the player's pages are written from (one source for every program). The files are
//! embedded when the launcher is built, so an installation needs no strings folder.
//! doc: docs/dev/reference/launcher.md#messages

use std::collections::HashMap;

use crate::languages::{LANGUAGES, Language};

/// The launcher's own keys start with it (`gen.py` accepts such a key though no setting names it).
pub const PREFIX: &str = "launcher.";

pub const TITLE: &str = "launcher.title";
pub const NO_GAME_DEV: &str = "launcher.no-game.dev";
pub const NO_GAME_INSTALLED: &str = "launcher.no-game.installed";
pub const CPU_TOO_OLD: &str = "launcher.cpu.too-old";
pub const START_FAILED: &str = "launcher.start-failed";
pub const CAUSE_VULKAN: &str = "launcher.cause.vulkan";
pub const CAUSE_NOT_PREPARED_DEV: &str = "launcher.cause.not-prepared.dev";
pub const CAUSE_NOT_PREPARED_INSTALLED: &str = "launcher.cause.not-prepared.installed";
/// `launcher.exit.<code>`: the meaning of each code of `docs/dev/reference/build.md#running` but 0.
pub const EXIT_PREFIX: &str = "launcher.exit.";
pub const EXIT_OTHER: &str = "launcher.exit.other";
pub const DETAIL: &str = "launcher.detail";
pub const CODE: &str = "launcher.code";
pub const LOG: &str = "launcher.log";
pub const LOG_RUN: &str = "launcher.log.run";
pub const LOG_NONE: &str = "launcher.log.none";
/// The window's own words (`launcher.home.<name>`), by name.
pub const HOME_PREFIX: &str = "launcher.home.";
pub const HOME: [&str; 52] = [
    "play",
    "ready",
    "running",
    "running-help",
    "closing",
    "show",
    "close",
    "force",
    "stopped",
    "blocked",
    "install",
    "quick",
    "saves",
    "logs",
    "folder",
    "copy",
    "dismiss",
    "locked",
    "restore",
    "in-game",
    "first-run",
    "not-saved",
    "import",
    "import-done",
    "import-done-kept",
    "import-none",
    "import-own",
    "import-running",
    "import-failed",
    "mods",
    "mods-help",
    "mods-none",
    "mods-files",
    "mods-add",
    "mods-folder",
    "mods-added",
    "mods-not",
    "mods-there",
    "mods-failed",
    "dlss5-help",
    "dlss5-there",
    "dlss5-add",
    "dlss5-replace",
    "dlss5-added",
    "dlss5-not",
    "dlss5-changed",
    "dlss5-failed",
    "steam",
    "steam-done",
    "steam-running",
    "steam-none",
    "steam-failed",
];

/// Every key the launcher names but the exit codes' (`report::EXIT_CODES` names those).
pub const KEYS: [&str; 14] = [
    TITLE,
    NO_GAME_DEV,
    NO_GAME_INSTALLED,
    CPU_TOO_OLD,
    START_FAILED,
    CAUSE_VULKAN,
    CAUSE_NOT_PREPARED_DEV,
    CAUSE_NOT_PREPARED_INSTALLED,
    EXIT_OTHER,
    DETAIL,
    CODE,
    LOG,
    LOG_RUN,
    LOG_NONE,
];

/// The codes of the languages the launcher has, English first.
pub fn languages() -> impl Iterator<Item = &'static str> {
    LANGUAGES.iter().map(|l| l.code)
}

/// The language for the system's preferred interface languages (BCP 47 tags, most preferred first): the first tag
/// one of `assets/strings/languages.tsv` answers for (its code or a desktop tag, any case, `_` read as `-`), trying
/// the whole tag, then without its last subtags down to language and one subtag ("zh-Hant-TW" is zh-Hant), then the
/// language's `xx-*` row ("es-MX" is es-419), then the language alone ("pt-PT" is pt-BR, "en-GB" en). None: English.
/// doc: docs/dev/reference/settings.md#languages
pub fn choose(preferred: &[String]) -> &'static str {
    choose_in(preferred, LANGUAGES)
}

fn choose_in(preferred: &[String], table: &'static [Language]) -> &'static str {
    preferred.iter().find_map(|tag| lookup(&tag.trim().replace('_', "-"), table)).unwrap_or("en")
}

fn lookup(tag: &str, table: &'static [Language]) -> Option<&'static str> {
    let named = |candidate: &str| {
        let answers = |l: &&Language| {
            l.code.eq_ignore_ascii_case(candidate) || l.desktop.iter().any(|t| t.eq_ignore_ascii_case(candidate))
        };
        table.iter().find(answers).map(|l| l.code)
    };
    let subtags: Vec<&str> = tag.split('-').filter(|s| !s.is_empty()).collect();
    let language = subtags.first()?;
    (2..=subtags.len())
        .rev()
        .find_map(|n| named(&subtags[..n].join("-")))
        .or_else(|| if subtags.len() > 1 { named(&format!("{language}-*")) } else { None })
        .or_else(|| named(language))
}

/// The preferred languages of a POSIX environment: `LANGUAGE` (a list), then the first of `LC_ALL`, `LC_MESSAGES`
/// and `LANG` that is set; `pt_BR.UTF-8` is given as `pt-BR`. `C` and `POSIX` are no language.
pub fn posix_languages(var: impl Fn(&str) -> Option<String>) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    let mut add = |value: &str| {
        let tag = value.split(['.', '@']).next().unwrap_or("").replace('_', "-");
        if !tag.is_empty() && tag != "C" && tag != "POSIX" {
            out.push(tag);
        }
    };
    if let Some(list) = var("LANGUAGE") {
        list.split(':').for_each(&mut add);
    }
    if let Some(v) = ["LC_ALL", "LC_MESSAGES", "LANG"].iter().filter_map(|n| var(n)).find(|v| !v.is_empty()) {
        add(&v);
    }
    out
}

/// One language's texts, with English under each missing one.
#[derive(Clone, Debug)]
pub struct Texts {
    pub language: &'static str,
    chosen: HashMap<String, String>,
    english: HashMap<String, String>,
}

include!(concat!(env!("OUT_DIR"), "/setup.rs"));

impl Texts {
    pub fn setup(language: &str) -> Self {
        let language = languages().find(|c| *c == language).unwrap_or("en");
        Self { language, chosen: parse(setup_file(language)), english: parse(setup_file("en")) }
    }

    /// The window's texts: the launcher's own and those of the settings it offers.
    pub fn home(language: &str) -> Self {
        let mut texts = Self::new(language);
        texts.chosen.extend(parse_all(home_file(texts.language)));
        texts.english.extend(parse_all(home_file("en")));
        texts
    }

    pub fn new(language: &str) -> Texts {
        let file = |code: &str| LANGUAGES.iter().find(|l| l.code == code).map(|l| parse(l.json)).unwrap_or_default();
        let language = languages().find(|c| *c == language).unwrap_or("en");
        Texts { language, chosen: file(language), english: file("en") }
    }

    /// The text of `key`; the key itself when no file has it (never met: a test checks every key).
    pub fn get(&self, key: &str) -> String {
        self.chosen.get(key).or_else(|| self.english.get(key)).cloned().unwrap_or_else(|| key.to_string())
    }

    /// The text of `key` with each `{name}` replaced by its value.
    pub fn fill(&self, key: &str, values: &[(&str, &str)]) -> String {
        fill(&self.get(key), values)
    }

    /// Whether the language's own file has `key` (the tests' and the exit codes' question).
    pub fn has(&self, key: &str) -> bool {
        self.chosen.contains_key(key)
    }
}

/// `text` with each `{name}` of `values` replaced; other braces stay.
pub fn fill(text: &str, values: &[(&str, &str)]) -> String {
    values.iter().fold(text.to_string(), |t, (name, value)| t.replace(&format!("{{{name}}}"), value))
}

/// The launcher's texts of a strings file (a flat object of strings).
fn parse(text: &str) -> HashMap<String, String> {
    let mut all = parse_all(text);
    all.retain(|k, _| k.starts_with(PREFIX) || k.starts_with("language."));
    all
}

fn parse_all(text: &str) -> HashMap<String, String> {
    let Ok(serde_json::Value::Object(map)) = serde_json::from_str::<serde_json::Value>(text) else {
        return HashMap::new();
    };
    map.into_iter()
        .filter_map(|(k, v)| match v {
            serde_json::Value::String(s) => Some((k, s)),
            _ => None,
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tags(list: &[&str]) -> Vec<String> {
        list.iter().map(|s| s.to_string()).collect()
    }

    #[test]
    fn the_language_follows_the_systems_preference() {
        assert_eq!(choose(&tags(&["pt-BR", "en-US"])), "pt-BR");
        assert_eq!(choose(&tags(&["pt-PT"])), "pt-BR");
        assert_eq!(choose(&tags(&["en-GB", "pt-BR"])), "en");
        assert_eq!(choose(&tags(&["sr-Latn-RS", "pt-BR"])), "pt-BR"); // the first one the launcher has
        assert_eq!(choose(&tags(&["sr-Latn-RS"])), "en");
        assert_eq!(choose(&tags(&[])), "en");
        assert_eq!(choose(&tags(&["PT_br"])), "pt-BR");
    }

    /// Each tag a system may give, read through a table with the rows of `languages.tsv` that decide by region and
    /// script (made up here, so the test does not depend on which files exist): the region picks Spanish and Chinese.
    #[test]
    fn regions_and_scripts_pick_their_language() {
        const fn row(code: &'static str, desktop: &'static [&'static str]) -> Language {
            Language { code, desktop, json: "{}" }
        }
        static TABLE: [Language; 14] = [
            row("en", &[]),
            row("pt-BR", &["pt"]),
            row("es-419", &["es-*"]),
            row("es-ES", &["es"]),
            row("fr", &[]),
            row("de", &[]),
            row("it", &[]),
            row("nl", &[]),
            row("pl", &[]),
            row("ru", &[]),
            row("ja", &[]),
            row("ko", &[]),
            row("zh-Hans", &["zh", "zh-CN", "zh-SG", "zh-MY"]),
            row("zh-Hant", &["zh-TW", "zh-HK", "zh-MO"]),
        ];
        for (tag, code) in [
            ("es", "es-ES"),
            ("es-ES", "es-ES"),
            ("es-MX", "es-419"),
            ("es-419", "es-419"),
            ("es-US", "es-419"),
            ("zh", "zh-Hans"),
            ("zh-CN", "zh-Hans"),
            ("zh-SG", "zh-Hans"),
            ("zh-Hans-HK", "zh-Hans"),
            ("zh-TW", "zh-Hant"),
            ("zh-HK", "zh-Hant"),
            ("zh-Hant-TW", "zh-Hant"),
            ("fr-CA", "fr"),
            ("de-AT", "de"),
            ("nl-BE", "nl"),
            ("pl-PL", "pl"),
            ("ru-RU", "ru"),
            ("ja-JP", "ja"),
            ("ko-KR", "ko"),
            ("it-CH", "it"),
            ("en-AU", "en"),
            ("pt-PT", "pt-BR"),
            ("sr-Latn-RS", "en"),
        ] {
            assert_eq!(choose_in(&tags(&[tag]), &TABLE), code, "{tag}");
        }
    }

    #[test]
    fn a_posix_environment_names_its_languages() {
        let env = |pairs: &'static [(&'static str, &'static str)]| {
            move |n: &str| pairs.iter().find(|(k, _)| *k == n).map(|(_, v)| v.to_string())
        };
        assert_eq!(posix_languages(env(&[("LANG", "pt_BR.UTF-8")])), ["pt-BR"]);
        assert_eq!(posix_languages(env(&[("LANGUAGE", "ja:en_GB"), ("LANG", "C.UTF-8")])), ["ja", "en-GB"]);
        assert_eq!(posix_languages(env(&[("LC_ALL", ""), ("LANG", "de_DE@euro")])), ["de-DE"]);
        assert!(posix_languages(env(&[("LANG", "POSIX")])).is_empty());
    }

    #[test]
    fn placeholders_are_filled() {
        assert_eq!(
            fill("code {code} in {path}, {other}", &[("code", "3"), ("path", "C:\\x")]),
            "code 3 in C:\\x, {other}"
        );
        let t = Texts::new("pt-BR");
        assert_eq!(t.language, "pt-BR");
        assert!(t.fill(CODE, &[("code", "70")]).ends_with("70"));
        assert_eq!(Texts::new("xx").language, "en");
        assert_eq!(t.get("launcher.no-such-key"), "launcher.no-such-key");
    }

    /// Every key the launcher names is in every language, with the same placeholders, and every launcher.* key of
    /// the files is one the launcher names (no text left behind).
    #[test]
    fn every_language_has_every_text() {
        let placeholders = |s: &str| {
            let mut v: Vec<String> =
                s.split('{').skip(1).filter_map(|p| p.split_once('}')).map(|p| p.0.into()).collect();
            v.sort();
            v
        };
        let named: Vec<String> = KEYS
            .iter()
            .map(|k| k.to_string())
            .chain(crate::report::EXIT_CODES.iter().map(|c| format!("{EXIT_PREFIX}{c}")))
            .chain(HOME.iter().map(|k| format!("{HOME_PREFIX}{k}")))
            .collect();
        let english = Texts::new("en");
        for lang in languages() {
            let t = Texts::new(lang);
            for key in &named {
                assert!(t.has(key), "{lang}.json has no {key}");
                assert_eq!(placeholders(&t.get(key)), placeholders(&english.get(key)), "{lang}: {key}");
            }
            for key in t.chosen.keys() {
                assert!(named.contains(key), "{lang}.json: {key} is named by no part of the launcher");
            }
        }
    }

    /// The embedded files are every file of assets/strings (`languages.rs` is written from `languages.tsv`).
    #[test]
    fn every_strings_file_is_embedded() {
        let mut on_disk: Vec<String> = std::fs::read_dir(crate::repo_file("assets/strings"))
            .unwrap()
            .filter_map(|e| e.ok()?.file_name().to_str()?.strip_suffix(".json").map(String::from))
            .collect();
        on_disk.sort();
        let mut embedded: Vec<String> = languages().map(String::from).collect();
        embedded.sort();
        assert_eq!(on_disk, embedded);
    }
}
