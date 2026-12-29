//! What this PC has, as the game last found it: `pc-facts.tsv` beside the settings file (`runtime/core/base/
//! cfg_facts.c`). The launcher opens no graphics driver of its own, so before the game's first run it knows nothing
//! and offers what every PC has and the upscalers whose libraries are installed: the game checks the choice against the
//! graphics card, and draws its own picture where the card cannot.
//! doc: docs/dev/reference/settings.md#the-facts-file

use std::collections::HashSet;
use std::path::Path;

pub const FILE: &str = "pc-facts.tsv";
/// Taken as present before the first run: true of any desktop.
const COMMON: [&str; 2] = ["keep-awake", "desktop-window"];
/// The upscalers' libraries beside the game's program: a part of the file's name and the capability it brings.
pub const LIBRARIES: &str = "vendor-libs";
const ENGINES: [(&str, &str); 5] = [
    ("nvngx_dlss.", "dlss"),
    ("ngx-dlss.", "dlss"),
    ("nvngx_dlssnr", MODEL),
    ("fidelityfx_upscaler", "fsr"),
    ("xess", "xess"),
];
/// DLSS 5, by the file the player brings.
pub const MODEL: &str = "dlss5";
/// Comes and goes while the PC is on: its rows are always offered.
const TRANSIENT: &str = "gamepad";

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Facts {
    /// The game has run here and said what it found.
    pub known: bool,
    present: HashSet<String>,
    /// The graphics cards, monitors and display modes: the list's name, the setting's value and the name to show.
    listed: Vec<(String, (String, String))>,
}

impl Facts {
    /// What the game said in `config_dir`, or, before its first run, what the folder of its `program` tells.
    pub fn read(config_dir: &Path, program: Option<&Path>) -> Facts {
        let said = std::fs::read_to_string(config_dir.join(FILE)).map(|text| Facts::parse(&text)).unwrap_or_default();
        match program.and_then(Path::parent) {
            Some(dir) if !said.known => Facts::installed(&dir.join(LIBRARIES)),
            _ => said,
        }
    }

    fn installed(libraries: &Path) -> Facts {
        let mut facts = Facts::default();
        for entry in std::fs::read_dir(libraries).into_iter().flatten().flatten() {
            let name = entry.file_name().to_string_lossy().to_lowercase();
            let library = name.ends_with(".dll") || name.contains(".so");
            for (_, capability) in ENGINES.iter().filter(|(part, _)| library && name.contains(part)) {
                facts.present.insert(capability.to_string());
                if *capability != MODEL {
                    facts.present.insert("upscale-auto".into());
                }
            }
        }
        facts
    }

    pub fn parse(text: &str) -> Facts {
        let mut facts = Facts::default();
        for line in text.lines() {
            match *line.split('\t').collect::<Vec<_>>() {
                ["facts", "1"] => facts.known = true,
                ["capability", name, "1"] => {
                    facts.present.insert(name.to_string());
                }
                [list @ ("gpus" | "displays" | "display-modes"), value, name] => {
                    facts.listed.push((list.into(), (value.into(), name.into())))
                }
                _ => (),
            }
        }
        if facts.known { facts } else { Facts::default() }
    }

    /// A list's items: the setting's value and the name to show.
    pub fn list<'a>(&'a self, list: &'a str) -> impl Iterator<Item = &'a (String, String)> + 'a {
        self.listed.iter().filter(move |(l, _)| l == list).map(|(_, item)| item)
    }

    /// Offered from now on, before the game has said whether it runs here.
    pub fn offer(&mut self, capability: &str) {
        self.present.insert(capability.into());
    }

    pub fn has(&self, capability: &str) -> bool {
        capability == TRANSIENT || self.present.contains(capability) || !self.known && COMMON.contains(&capability)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn before_the_first_run_the_installed_upscalers_are_offered() {
        let root = std::env::temp_dir().join(format!("mtf-facts-{}", std::process::id()));
        let program = root.join("game.exe");
        std::fs::create_dir_all(root.join(LIBRARIES)).unwrap();
        assert!(!Facts::read(&root, Some(&program)).has("upscale-auto"));
        for name in ["nvngx_dlss.dll", "amd_fidelityfx_loader_vk.dll", "LICENSE-Intel-XeSS.txt"] {
            std::fs::write(root.join(LIBRARIES).join(name), "").unwrap();
        }
        let f = Facts::read(&root, Some(&program));
        assert!(!f.known && f.has("dlss") && f.has("upscale-auto") && !f.has("fsr") && !f.has("xess"));
        std::fs::write(root.join(LIBRARIES).join("amd_fidelityfx_upscaler_vk.dll"), "").unwrap();
        assert!(Facts::read(&root, Some(&program)).has("fsr") && !f.has(MODEL));
        for (name, capability) in [("nvngx_dlssnr.dll", MODEL), ("libnvidia-ngx-dlss.so.310.9.16", "dlss")] {
            std::fs::remove_dir_all(root.join(LIBRARIES)).unwrap();
            std::fs::create_dir_all(root.join(LIBRARIES)).unwrap();
            std::fs::write(root.join(LIBRARIES).join(name), "").unwrap();
            let f = Facts::read(&root, Some(&program));
            assert!(f.has(capability) && f.has("upscale-auto") == (capability == "dlss"), "{name}");
        }
        std::fs::write(root.join(FILE), "facts\t1\ncapability\tdlss\t0\n").unwrap();
        assert!(!Facts::read(&root, Some(&program)).has("dlss"), "the game's word wins");
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn the_games_file_says_what_the_pc_has() {
        let f = Facts::parse(
            "facts\t1\ncapability\tdlss\t1\ncapability\tfsr\t0\ngpus\t0\tCard A\ngpus\t2\tCard B\ndisplays\tTV\tTV\n",
        );
        assert!(f.known && f.has("dlss") && !f.has("fsr") && !f.has("keep-awake") && f.has("gamepad"));
        assert!(f.list("gpus").eq(&[("0".into(), "Card A".into()), ("2".into(), "Card B".into())]));
        assert!(f.list("displays").eq(&[("TV".into(), "TV".into())]) && f.list("").next().is_none());
    }

    #[test]
    fn before_the_first_run_only_what_every_pc_has_is_offered() {
        for text in ["", "capability\tdlss\t1\n", "facts\t2\ncapability\tdlss\t1\n"] {
            let f = Facts::parse(text);
            assert!(!f.known && !f.has("dlss") && f.has("desktop-window") && f.listed.is_empty(), "{text:?}");
        }
    }

    #[test]
    fn the_file_has_the_runtimes_name() {
        let header = std::fs::read_to_string(crate::repo_file("runtime/core/base/cfg_facts.h")).unwrap();
        assert!(header.contains(&format!("#define CFG_FACTS_FILE \"{FILE}\"")));
    }
}
