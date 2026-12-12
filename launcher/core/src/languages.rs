//! The launcher's languages, English first: written by `tools/settings/gen.py` from
//! `assets/strings/languages.tsv` (do not edit; `gen.py --check` fails when it differs).
//! doc: docs/dev/reference/launcher.md#messages

/// One language: its code, the system language tags that pick it ([`crate::texts::choose`]), its file.
pub struct Language {
    pub code: &'static str,
    pub desktop: &'static [&'static str],
    pub json: &'static str,
}

pub const LANGUAGES: &[Language] = &[
    Language { code: "en", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/en.json")) },
    Language { code: "pt-BR", desktop: &["pt"], json: include_str!(concat!(env!("OUT_DIR"), "/pt-BR.json")) },
    Language { code: "es-419", desktop: &["es-*"], json: include_str!(concat!(env!("OUT_DIR"), "/es-419.json")) },
    Language { code: "es-ES", desktop: &["es"], json: include_str!(concat!(env!("OUT_DIR"), "/es-ES.json")) },
    Language { code: "fr", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/fr.json")) },
    Language { code: "de", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/de.json")) },
    Language { code: "it", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/it.json")) },
    Language { code: "nl", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/nl.json")) },
    Language { code: "pl", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/pl.json")) },
    Language { code: "ru", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/ru.json")) },
    Language { code: "ja", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/ja.json")) },
    Language { code: "ko", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/ko.json")) },
    Language {
        code: "zh-Hans",
        desktop: &["zh", "zh-CN", "zh-SG", "zh-MY"],
        json: include_str!(concat!(env!("OUT_DIR"), "/zh-Hans.json")),
    },
    Language {
        code: "zh-Hant",
        desktop: &["zh-TW", "zh-HK", "zh-MO"],
        json: include_str!(concat!(env!("OUT_DIR"), "/zh-Hant.json")),
    },
];
