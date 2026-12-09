//! The launcher's texts, in the player's language: its own `launcher.*` keys of `assets/strings/<language>.json`, the
//! files the settings menu and the player's pages are written from (one source for every program). The files are
//! embedded when the launcher is built, so an installation needs no strings folder.
//! doc: docs/dev/reference/launcher.md#messages

use std::collections::HashMap;

/// The languages, English first (the fallback of a missing language or text): `tools/settings/gen.py`'s LANGUAGES.
const FILES: [(&str, &str); 2] = [
    ("en", include_str!("../../../assets/strings/en.json")),
    ("pt-BR", include_str!("../../../assets/strings/pt-BR.json")),
];
/// The launcher's own keys start with it (`gen.py` accepts such a key though no setting names it).
pub const PREFIX: &str = "launcher.";

pub const TITLE: &str = "launcher.title";
pub const NO_GAME_DEV: &str = "launcher.no-game.dev";
pub const NO_GAME_INSTALLED: &str = "launcher.no-game.installed";
pub const CPU_NEEDS_NOAVX2: &str = "launcher.cpu.needs-noavx2";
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

/// Every key the launcher names but the exit codes' (`report::EXIT_CODES` names those).
pub const KEYS: [&str; 15] = [
    TITLE,
    NO_GAME_DEV,
    NO_GAME_INSTALLED,
    CPU_NEEDS_NOAVX2,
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
    FILES.iter().map(|(code, _)| *code)
}

/// The language for the system's preferred interface languages (BCP 47 tags, most preferred first), as the settings
/// menu chooses (`runtime/ui/ui_strings.c`): any Portuguese is pt-BR, then the same tag, then the same language
/// ("en-GB" is en); none of them: English.
pub fn choose(preferred: &[String]) -> &'static str {
    for tag in preferred {
        let tag = tag.trim().replace('_', "-");
        let lang = tag.split('-').next().unwrap_or("").to_ascii_lowercase();
        if lang == "pt" {
            return "pt-BR";
        }
        if let Some(code) = languages().find(|c| c.eq_ignore_ascii_case(&tag)) {
            return code;
        }
        if let Some(code) = languages().find(|c| c.split('-').next().is_some_and(|l| l.eq_ignore_ascii_case(&lang))) {
            return code;
        }
    }
    "en"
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

impl Texts {
    pub fn new(language: &str) -> Texts {
        let file = |code: &str| FILES.iter().find(|(c, _)| *c == code).map(|(_, text)| parse(text)).unwrap_or_default();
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
    let Ok(serde_json::Value::Object(map)) = serde_json::from_str::<serde_json::Value>(text) else {
        return HashMap::new();
    };
    map.into_iter()
        .filter(|(k, _)| k.starts_with(PREFIX))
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
        assert_eq!(choose(&tags(&["ja-JP", "pt-BR"])), "pt-BR"); // the first one the launcher has
        assert_eq!(choose(&tags(&["ja-JP"])), "en");
        assert_eq!(choose(&tags(&[])), "en");
        assert_eq!(choose(&tags(&["PT_br"])), "pt-BR");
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

    /// The embedded files are every file of assets/strings.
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
