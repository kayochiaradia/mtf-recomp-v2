//! What the launcher's window shows and does, without a window: whether the game can start, runs or is closing, how
//! its last run ended, and the settings. The window (`launcher/app/src/home/`) draws it and starts the game.
//! doc: docs/dev/reference/launcher.md#the-window

use std::path::{Path, PathBuf};

use crate::facts::{self, Facts};
use crate::folders::Folders;
use crate::install::{Found, Installation};
use crate::mods::{self, Mod};
use crate::neural_model;
use crate::platform::Run;
use crate::report::{self, Message};
use crate::rows::ROWS;
use crate::save_import::{Imported, Refused};
use crate::settings::{Row, Settings};
use crate::steam;
use crate::texts::{self, HOME_PREFIX, Texts};

/// The settings of the first page, what a player changes before the first match, each with the text that names it
/// away from its section (empty: its own).
pub const QUICK: [(&str, &str); 4] =
    [("fullscreen", ""), ("output-lines", ""), ("upscaler", "section.graphics.aa"), ("frame-rate-cap", "")];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    /// This program can start.
    Ready,
    /// Nothing can start here (`Home::notice` says why).
    Blocked,
    Running,
    /// The player asked the game to close; `late`: it had its time and still runs.
    Closing {
        late: bool,
    },
}

/// What came of importing a save, of adding or turning a mod, of adding the DLSS 5 file, or of adding the game to Steam.
pub struct ImportNote {
    pub done: bool,
    pub text: String,
}

pub struct Home {
    pub texts: Texts,
    pub inst: Installation,
    pub folders: Folders,
    pub settings: Settings,
    pub facts: Facts,
    pub state: State,
    /// The program to start, when there is one.
    pub program: Option<PathBuf>,
    /// Why nothing can start, or how the last run failed.
    pub notice: Option<Message>,
    /// Why the last change of a setting was not saved.
    pub not_saved: Option<String>,
    pub import: Option<ImportNote>,
    pub mods: Vec<Mod>,
    pub mods_note: Option<ImportNote>,
    /// The DLSS 5 file is in its place.
    pub model: bool,
    pub model_note: Option<ImportNote>,
    /// The game was ended by force: its exit code says nothing.
    forced: bool,
    system_languages: Vec<String>,
}

impl Home {
    pub fn new(inst: Installation, found: Found, folders: Folders, system_languages: Vec<String>) -> Home {
        let settings = Settings::load(&folders.config);
        let texts = Texts::home(language(&settings, &system_languages));
        let (state, program, notice) = match found {
            Found::Game { program } => (State::Ready, Some(program), None),
            Found::NoGame => (State::Blocked, None, Some(report::no_game(&texts, &inst))),
            Found::CpuCannot { .. } => (State::Blocked, None, Some(report::cpu_cannot(&texts))),
        };
        let facts = Facts::read(&folders.config, program.as_deref());
        let mut home = Home {
            texts,
            inst,
            folders,
            settings,
            facts,
            state,
            program,
            notice,
            not_saved: None,
            import: None,
            mods: vec![],
            mods_note: None,
            model: false,
            model_note: None,
            forced: false,
            system_languages,
        };
        home.look_at_model();
        home
    }

    /// One of the window's own words.
    pub fn text(&self, name: &str) -> String {
        self.texts.get(&format!("{HOME_PREFIX}{name}"))
    }

    /// A running game owns the settings file: its menu writes it.
    pub fn locked(&self) -> bool {
        matches!(self.state, State::Running | State::Closing { .. })
    }

    pub fn started(&mut self) {
        self.state = State::Running;
        self.notice = None;
        self.not_saved = None;
        self.import = None;
        self.forced = false;
    }

    /// Nothing was started: the game runs already, started some other way.
    pub fn not_started(&mut self) {
        self.state = State::Ready;
    }

    pub fn closing(&mut self) {
        if self.state == State::Running {
            self.state = State::Closing { late: false };
        }
    }

    /// The time a closing game has to save is over.
    pub fn close_is_late(&mut self) {
        if let State::Closing { late } = &mut self.state {
            *late = true;
        }
    }

    pub fn ended_by_force(&mut self) {
        self.forced = true;
    }

    /// The run is over: what it left on disk is read again.
    pub fn ended(&mut self, run: &Run) {
        self.state = State::Ready;
        self.notice = match run {
            Run::StartFailed(reason) => Some(report::start_failed(&self.texts, reason)),
            Run::Ended(_) if self.forced => None,
            Run::Ended(end) => report::ended(&self.texts, &self.inst, end),
        };
        self.settings = Settings::load(&self.folders.config);
        self.facts = Facts::read(&self.folders.config, self.program.as_deref());
        self.follow_language();
    }

    pub fn imported(&mut self, picked: &Path, result: Result<Imported, Refused>) {
        let folder = picked.display().to_string();
        let fill = |name: &str, values: &[(&str, &str)]| self.texts.fill(&format!("{HOME_PREFIX}{name}"), values);
        let done = result.is_ok();
        let text = match result {
            Ok(Imported { backup: Some(kept), .. }) => {
                fill("import-done-kept", &[("folder", &kept.display().to_string())])
            }
            Ok(_) => fill("import-done", &[]),
            Err(Refused::NoSave) => fill("import-none", &[("folder", &folder)]),
            Err(Refused::Own) => fill("import-own", &[]),
            Err(Refused::Running) => fill("import-running", &[]),
            Err(Refused::Io(reason)) => fill("import-failed", &[("reason", &reason)]),
        };
        self.import = Some(ImportNote { done, text });
    }

    pub fn added_to_steam(&mut self, result: Result<(), steam::Refused>) {
        let (done, text) = match result {
            Ok(()) => (true, self.text("steam-done")),
            Err(steam::Refused::Absent) => (false, self.text("steam-none")),
            Err(steam::Refused::Running) => (false, self.text("steam-running")),
            Err(steam::Refused::Io(reason)) => {
                (false, self.texts.fill(&format!("{HOME_PREFIX}steam-failed"), &[("reason", &reason)]))
            }
        };
        self.import = Some(ImportNote { done, text });
    }

    /// Reads the mods folder again.
    pub fn look_at_mods(&mut self) {
        self.mods = mods::list(&self.folders.mods);
    }

    pub fn turn_mod(&mut self, name: &str, on: bool) {
        self.mods_note = mods::turn(&self.folders.mods, name, on).err().map(|e| {
            let text = self.texts.fill(&format!("{HOME_PREFIX}not-saved"), &[("reason", &e.to_string())]);
            ImportNote { done: false, text }
        });
        self.look_at_mods();
    }

    pub fn mod_added(&mut self, archive: &Path, result: Result<Vec<String>, mods::Refused>) {
        let file = archive.file_name().unwrap_or_default().to_string_lossy();
        let fill = |name: &str, values: &[(&str, &str)]| self.texts.fill(&format!("{HOME_PREFIX}{name}"), values);
        let done = result.is_ok();
        let text = match result {
            Ok(names) => fill("mods-added", &[("name", &names.join(", "))]),
            Err(mods::Refused::NoMod) => fill("mods-not", &[("file", &file)]),
            Err(mods::Refused::There(name)) => fill("mods-there", &[("name", &name)]),
            Err(mods::Refused::Io(reason)) => fill("mods-failed", &[("reason", &reason)]),
        };
        self.mods_note = Some(ImportNote { done, text });
        self.look_at_mods();
    }

    /// Where the game looks for the upscalers' files.
    pub fn libraries(&self) -> Option<PathBuf> {
        Some(self.program.as_deref()?.parent()?.join(facts::LIBRARIES))
    }

    /// The DLSS 5 file can be of use here: it is a Windows library that DLSS's own runtime loads.
    pub fn takes_model(&self) -> bool {
        cfg!(windows) && self.program.is_some() && self.facts.has("dlss")
    }

    fn look_at_model(&mut self) {
        self.model = self.libraries().is_some_and(|dir| neural_model::installed(&dir));
    }

    pub fn model_added(&mut self, picked: &Path, result: Result<(), neural_model::Refused>) {
        let file = picked.file_name().unwrap_or_default().to_string_lossy();
        let fill = |name: &str, values: &[(&str, &str)]| self.texts.fill(&format!("{HOME_PREFIX}{name}"), values);
        let done = result.is_ok();
        let text = match result {
            Ok(()) => fill("dlss5-added", &[]),
            Err(neural_model::Refused::NotIt) => fill("dlss5-not", &[("file", &file)]),
            Err(neural_model::Refused::Changed) => fill("dlss5-changed", &[("file", &file)]),
            Err(neural_model::Refused::Io(reason)) => fill("dlss5-failed", &[("reason", &reason)]),
        };
        if done {
            self.facts.offer(facts::MODEL); // its settings show at once; the game says at its next start if it runs
        }
        self.model_note = Some(ImportNote { done, text });
        self.look_at_model();
    }

    pub fn choose(&mut self, key: &'static str, value: &str) {
        self.change(&[(key, value)]);
    }

    /// Every setting of a page back to its default.
    pub fn restore(&mut self, page: &str) {
        let rows: Vec<_> = ROWS.iter().filter(|r| r.page == page).map(|r| (r.key, r.default)).collect();
        self.change(&rows);
    }

    pub fn page_changed(&self, page: &str) -> bool {
        ROWS.iter().any(|r| r.page == page && self.settings.changed(r))
    }

    pub fn rows<'a>(&'a self, page: &'a str, section: &'a str) -> impl Iterator<Item = &'static Row> + 'a {
        ROWS.iter().filter(move |r| r.page == page && r.section == section && self.settings.visible(r, &self.facts))
    }

    fn change(&mut self, changes: &[(&'static str, &str)]) {
        if self.locked() {
            return;
        }
        self.not_saved = self.settings.choose(changes).err();
        self.follow_language();
    }

    fn follow_language(&mut self) {
        let now = language(&self.settings, &self.system_languages);
        if now != self.texts.language {
            self.texts = Texts::home(now);
        }
    }
}

/// The game menu's own language, which "Automatic" takes from the system here.
fn language(settings: &Settings, system: &[String]) -> &'static str {
    let chosen = settings.value("menu-language");
    texts::languages().find(|code| *code == chosen).unwrap_or_else(|| texts::choose(system))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::install::Layout;
    use crate::output::read_report;
    use crate::platform::Ended;
    use crate::settings;

    fn home(name: &str) -> Home {
        let root = std::env::temp_dir().join(format!("mtf-home-{name}-{}", std::process::id()));
        let inst = Installation { layout: Layout::Installed, root: root.clone(), programs: vec![], marked: true };
        let folders = Folders {
            config: root.join("config"),
            saves: root.join("save"),
            backups: root.join("b"),
            logs: root.join("logs"),
            mods: root.join("mods"),
        };
        Home::new(inst, Found::Game { program: "g.exe".into() }, folders, vec!["pt-BR".into()])
    }
    fn ended(code: i64) -> Run {
        Run::Ended(Ended { code, pid: 1, first_pid: 1, report: read_report(&b""[..]) })
    }
    fn clean(h: &Home) {
        let _ = std::fs::remove_dir_all(&h.inst.root);
    }

    #[test]
    fn a_failed_run_is_told_and_a_new_one_clears_it() {
        let mut h = home("failed");
        h.started();
        assert!(h.locked() && h.state == State::Running);
        h.ended(&ended(70));
        assert_eq!(h.state, State::Ready);
        assert!(h.notice.as_ref().unwrap().text.starts_with(&h.texts.get("launcher.exit.70")));
        h.started();
        assert!(h.notice.is_none());
        h.ended(&ended(0));
        assert!(h.notice.is_none());
    }

    #[test]
    fn a_game_ended_by_force_is_no_failure() {
        let mut h = home("forced");
        h.started();
        h.closing();
        h.close_is_late();
        assert_eq!(h.state, State::Closing { late: true });
        h.ended_by_force();
        h.ended(&ended(1));
        assert!(h.notice.is_none() && h.state == State::Ready);
        h.close_is_late(); // the timer of the run before
        assert_eq!(h.state, State::Ready);
    }

    #[test]
    fn settings_are_the_running_games() {
        let mut h = home("locked");
        h.started();
        h.choose("volume", "50");
        assert_eq!(h.settings.value("volume"), "100");
        std::fs::create_dir_all(&h.folders.config).unwrap();
        std::fs::write(h.folders.config.join(settings::FILE), "volume = 20\n").unwrap();
        h.ended(&ended(0));
        assert_eq!(h.settings.value("volume"), "20");
        h.restore("sound");
        assert!(!h.page_changed("sound"));
        clean(&h);
    }

    #[test]
    fn the_window_speaks_the_menus_language() {
        let mut h = home("language");
        assert_eq!(h.texts.language, "pt-BR");
        h.choose("menu-language", "ja");
        assert_eq!(h.texts.language, "ja");
        h.choose("menu-language", "auto");
        assert_eq!(h.texts.language, "pt-BR");
        clean(&h);
    }

    #[test]
    fn the_dlss5_file_is_added_beside_the_game() {
        let mut h = home("model");
        h.program = Some(h.inst.root.join("game.exe"));
        let picked = h.inst.root.join(neural_model::FILE);
        std::fs::create_dir_all(&h.inst.root).unwrap();
        let libraries = h.libraries().unwrap();
        for (bytes, there) in [(vec![], false), (neural_model::tests::library(64), true)] {
            std::fs::write(&picked, bytes).unwrap();
            let result = neural_model::add(&picked, &libraries);
            h.model_added(&picked, result);
            assert!(h.model == there && h.model_note.as_ref().is_some_and(|n| n.done == there));
        }
        assert!(libraries.join(neural_model::FILE).is_file());
        assert!(h.facts.has(facts::MODEL), "its settings show at once");
        h.facts = Facts::parse("facts\t1\ncapability\tdlss\t1\n");
        assert_eq!(h.takes_model(), cfg!(windows));
        h.facts = Facts::parse("facts\t1\n");
        assert!(!h.takes_model());
        clean(&h);
    }

    #[test]
    fn mods_are_shown_added_and_turned() {
        let mut h = home("mods");
        let archive = h.inst.root.join("Song.zip");
        std::fs::create_dir_all(&h.inst.root).unwrap();
        std::fs::write(&archive, crate::zip::tests::zip(&[("42/a.bin", 1, b"a")])).unwrap();
        let result = mods::add(&archive, &h.folders.mods);
        h.mod_added(&archive, result);
        assert!(h.mods_note.as_ref().is_some_and(|n| n.done && n.text.contains("Song")));
        h.turn_mod("Song", false);
        assert!(h.mods.len() == 1 && !h.mods[0].on && h.mods_note.is_none());
        let again = mods::add(&archive, &h.folders.mods);
        h.mod_added(&archive, again);
        assert!(h.mods_note.as_ref().is_some_and(|n| !n.done && n.text.contains("Song")));
        clean(&h);
    }

    #[test]
    fn nothing_starts_where_no_game_is() {
        let mut h = home("blocked");
        h = Home::new(h.inst, Found::NoGame, h.folders, vec![]);
        assert!(h.state == State::Blocked && h.program.is_none() && h.notice.is_some());
    }

    #[test]
    fn the_first_pages_settings_exist_and_every_row_has_words() {
        for (key, _) in QUICK {
            assert!(settings::row(key).is_some(), "{key}");
        }
        for lang in texts::languages() {
            let t = Texts::home(lang);
            for r in ROWS {
                let choices = r.choices.iter().map(|c| c.label);
                for key in [r.label, r.help].into_iter().chain(choices) {
                    assert!(t.has(key), "{lang}: {key}");
                }
            }
            for p in crate::rows::PAGES {
                assert!(t.has(p.label) && p.sections.iter().all(|s| t.has(s.label)), "{lang}: {}", p.id);
            }
        }
    }
}
