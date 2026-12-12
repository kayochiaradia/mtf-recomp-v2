//! Player wording of the runner's stable codes, independent of its English diagnostics.
//! doc: docs/dev/reference/setup-program.md#runner-contract

use mtf_launcher_core::texts::Texts;

pub const PREFIX: &str = "launcher.setup.";
pub fn text(t: &Texts, key: &str) -> String {
    t.get(&format!("{PREFIX}{key}"))
}
pub fn fill(t: &Texts, key: &str, values: &[(&str, &str)]) -> String {
    t.fill(&format!("{PREFIX}{key}"), values)
}

const CODES: &[(&str, &str)] = &[
    ("bad-option", "usage"),
    ("in-use", "in-use"),
    ("cpu-level", "cpu-level"),
    ("folder-not-writable", "folder-not-writable"),
    ("path-too-long", "path-too-long"),
    ("disk-space", "disk-space"),
    ("tool-missing", "tool-missing"),
    ("copy-not-found", "copy-not-found"),
    ("copy-encrypted", "copy-encrypted"),
    ("copy-wrong-game", "copy-wrong-game"),
    ("copy-wrong-version", "copy-wrong-version"),
    ("copy-incomplete", "copy-incomplete"),
    ("copy-damaged", "copy-damaged"),
    ("copy-moved", "copy-moved"),
    ("extract-failed", "step.extract"),
    ("romfs-failed", "step.romfs"),
    ("lift-failed", "step.lift"),
    ("compile-failed", "step.link"),
    ("link-failed", "step.link"),
    ("probe-failed", "step.nvn"),
    ("capture-failed", "step.capture"),
    ("shaders-extract-failed", "step.shader-extract"),
    ("translate-failed", "step.shader-translate"),
    ("pack-failed", "step.shader-pack"),
    ("finish-failed", "step.finish"),
    ("step-crashed", "check-log"),
    ("cancelled", "cancelled"),
    ("vendor-http", "vendor-http"),
    ("vendor-network", "vendor-network"),
    ("vendor-size", "vendor-hash"),
    ("vendor-hash", "vendor-hash"),
    ("vendor-license", "vendor-license"),
    ("vendor-space", "disk-space"),
    ("vendor-destination", "folder-not-writable"),
    ("vendor-foreign", "vendor-foreign"),
    ("vendor-unavailable", "vendor-unavailable"),
    ("vendor-metadata", "tool-missing"),
    ("vendor-step", "check-log"),
    ("vulkan-missing", "vulkan-missing"),
    ("memory-low", "memory-low"),
    ("copy-changed", "state-reset"),
    ("state-reset", "state-reset"),
    ("shaders-untranslated", "shaders-untranslated"),
];

pub fn problem(t: &Texts, code: &str) -> String {
    let key = CODES.iter().find(|(c, _)| *c == code).map(|(_, k)| *k).unwrap_or(match code {
        "python" | "runner" => "tool-missing",
        "stalled" | "usage" | "version" | "protocol" | "io" | "nonempty" => code,
        _ => "check-log",
    });
    if key.starts_with("step.") { format!("{} · {}", text(t, key), text(t, "check-log")) } else { text(t, key) }
}
pub fn step(t: &Texts, id: &str) -> String {
    let id = match id {
        "link-nro" => "link",
        "lift-nro" => "lift",
        s => s,
    };
    let key = format!("{PREFIX}step.{id}");
    if t.has(&key) { t.get(&key) } else { id.into() }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeSet;
    #[test]
    fn codes_match_python_table_and_have_translations() {
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tools/setup/codes.py");
        let python = std::fs::read_to_string(path).unwrap();
        // Extract the constructor calls even when Python formatters wrap their arguments.
        let table = python.split_once("TABLE: tuple[Code, ...] = (").unwrap().1.split_once("\n)").unwrap().0;
        let actual: BTreeSet<_> = ["_e(", "_w("]
            .into_iter()
            .flat_map(|prefix| table.split(prefix).skip(1))
            .map(|row| row.trim_start().strip_prefix('"').unwrap().split('"').next().unwrap())
            .collect();
        assert_eq!(actual, CODES.iter().map(|(code, _)| *code).collect());
        for lang in mtf_launcher_core::texts::languages() {
            let t = Texts::setup(lang);
            for (_, key) in CODES {
                assert!(t.has(&format!("{PREFIX}{key}")), "{lang}: {key}");
            }
        }
    }
}
