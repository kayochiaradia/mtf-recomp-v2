//! Made-up states of the window, for the documents' pictures and the layout tests: nothing of this PC's is read and
//! no game starts.
//! doc: docs/dev/reference/launcher.md#how-it-is-tested

use mtf_launcher_core::facts::Facts;
use mtf_launcher_core::folders::Folders;
use mtf_launcher_core::home::Home;
use mtf_launcher_core::install::{Found, Installation, Layout};
use mtf_launcher_core::mods::Mod;
use mtf_launcher_core::output::read_report;
use mtf_launcher_core::platform::{Ended, Run};
use mtf_launcher_core::rows::PAGES;
use mtf_launcher_core::save_import::Imported;
use mtf_launcher_core::settings::Settings;

use super::screen::Screen;

pub const STATES: [&str; 18] = [
    "ready",
    "first-run",
    "failed",
    "imported",
    "running",
    "closing",
    "blocked",
    "display",
    "graphics",
    "dlss5",
    "choices",
    "sound",
    "controls",
    "game",
    "interface",
    "advanced",
    "mods",
    "no-mods",
];

/// The window in one of [`STATES`], in `language` (a language tag).
pub fn state(name: &str, language: &str) -> Option<(Home, Screen)> {
    if !STATES.contains(&name) {
        return None;
    }
    let root = std::path::PathBuf::from("MTF Recomp");
    let none = root.join("demo"); // no such folder: every setting at its default
    let inst = Installation { layout: Layout::Installed, root, programs: vec!["mtf-recomp.exe".into()], marked: true };
    let folders =
        Folders { config: none.clone(), saves: none.clone(), backups: none.clone(), logs: none.clone(), mods: none };
    let found = if name == "blocked" {
        Found::CpuCannot { level: 2 }
    } else {
        Found::Game { program: "mtf-recomp.exe".into() }
    };
    let mut home = Home::new(inst, found, folders, vec![language.into()]);
    if name != "first-run" {
        let has = [
            "dlss",
            "fsr",
            "upscale-auto",
            "reflex-boost",
            "keep-awake",
            "desktop-window",
            "hd-rumble",
            "several-displays",
            "display-modes",
        ];
        let lines: String = has.iter().map(|c| format!("capability\t{c}\t1\n")).collect();
        let lists = "displays\tTV\tTV\ndisplay-modes\t1920x1080@120\t1920 × 1080, 120 Hz\n";
        home.facts = Facts::parse(&format!("facts\t1\n{lines}{lists}"));
    }
    if name == "display" {
        home.settings = Settings::demo(&[("fullscreen", "1"), ("fullscreen-mode", "1920x1080@120")]);
    }
    match name {
        "failed" => {
            let text = "fatal: nvn: a table is missing\n";
            let report = read_report(text.as_bytes());
            home.started();
            home.ended(&Run::Ended(Ended { code: 70, pid: 1, first_pid: 1, report }));
        }
        "imported" => {
            let kept = std::path::PathBuf::from("save-backups").join("before-import-1");
            let done = Imported { from: "save400.dat".into(), backup: Some(kept) };
            home.imported(std::path::Path::new("save"), Ok(done));
        }
        "running" => home.started(),
        "closing" => {
            home.started();
            home.closing();
            home.close_is_late();
        }
        _ => (),
    }
    let mut screen = Screen::new(false, true);
    screen.mods = name.ends_with("mods");
    if name == "mods" {
        let made_up = |name: &str, files, on| Mod { name: name.into(), files, on };
        home.mods = vec![made_up("Classic music", 24, true), made_up("Rainy opening", 1, false)];
    }
    screen.page = PAGES.iter().find(|p| p.id == name);
    if name == "choices" {
        screen.open = Some("upscaler");
    }
    if name == "dlss5" {
        home.settings = Settings::demo(&[("upscaler", "dlss"), ("dlss5", "1")]);
        home.model_added(std::path::Path::new("nvngx_dlssnr.dll"), Ok(()));
        home.model = true;
        screen.to_model = true;
    }
    if ["first-run", "choices", "dlss5"].contains(&name) {
        screen.page = PAGES.iter().find(|p| p.id == "graphics");
    }
    Some((home, screen))
}
