//! The launcher's window: play, the settings, and the game while it runs. It draws `mtf_launcher_core::home` and does
//! what the player asks. The game runs on a thread of its own (`Platform::run` waits for it), so the window stays
//! live and costs nothing while the player plays.
//! doc: docs/dev/reference/launcher.md#the-window

mod cover;
mod demo;
mod mods;
mod screen;
mod settings;

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Arc;
use std::time::Duration;

use mtf_launcher_core::home::{Home, State};
use mtf_launcher_core::install;
use mtf_launcher_core::neural_model;
use mtf_launcher_core::platform::{Platform, Run};
use mtf_launcher_core::save_import::{self, Imported, Refused};
use mtf_launcher_core::steam::{self, Shortcut};
use mtf_launcher_core::{command, flow, folders, mods as player_mods};
use mtf_ui::appearance::Appearance;
use mtf_ui::desktop::{self, Client, Sender, Window};
use mtf_ui::{Error, picture};

use screen::{Action, Screen};

/// Writes a picture of the window instead of opening it: `MTF_LAUNCHER_CAPTURE=<file.png>`, with
/// `MTF_LAUNCHER_DEMO=<language>/<state>` for one of `demo::STATES` (the documents' pictures).
const CAPTURE_ENV: &str = "MTF_LAUNCHER_CAPTURE";
const DEMO_ENV: &str = "MTF_LAUNCHER_DEMO";
/// The separate setup program, when the package's folder is the installation.
const SETUP: &str = if cfg!(windows) { "MTF-Setup.exe" } else { "mtf-setup" };
/// How long a closing game has to save before the window offers to end it.
const CLOSE_TIME: Duration = Duration::from_secs(10);

enum Message {
    /// The game ended; none: it was not started, as it runs already.
    Ended(Option<Run>),
    CloseLate,
    /// The folder the player picked and what came of it; none: they picked none.
    Imported(Option<(PathBuf, Result<Imported, Refused>)>),
    /// The archive the player picked and the mods it had; none: they picked none.
    Steam(Result<(), steam::Refused>),
    Added(Option<(PathBuf, Result<Vec<String>, player_mods::Refused>)>),
    /// The DLSS 5 file the player picked and what came of it; none: they picked none.
    Model(Option<(PathBuf, Result<(), neural_model::Refused>)>),
}

/// The player closed the window. While the game runs, or a save or a mod is being copied, it is only hidden: ending the
/// launcher would end that too.
#[derive(Default)]
struct Leaving {
    hidden: bool,
    ended: bool,
}

impl Leaving {
    fn close(&mut self, busy: bool) {
        if busy {
            self.hidden = true;
        } else {
            self.ended = true;
        }
    }

    /// What it waited for is over: the window comes back only to say what went wrong.
    fn done(&mut self, failed: bool) {
        self.ended |= self.hidden && !failed;
        self.hidden = false;
    }
}

struct Launcher<P: Platform> {
    home: Home,
    screen: Screen,
    platform: P,
    /// Another platform value, for the thread a run waits on.
    new_platform: fn() -> P,
    sender: Sender<Message>,
    /// The launcher's folder, with the fonts and the mark.
    dir: PathBuf,
    leaving: Leaving,
    /// A folder or an archive is being picked, or its save or mod copied.
    importing: bool,
    clipboard: Option<arboard::Clipboard>,
}

impl<P: Platform + 'static> Launcher<P> {
    fn play(&mut self) {
        let ready = self.home.state == State::Ready && !self.importing;
        let Some(program) = self.home.program.clone().filter(|_| ready) else { return };
        let cmd = command::build(&self.home.inst, &program, &[], |name| self.platform.env(name).is_some());
        let (key, programs) = (install::instance_key(&self.home.inst), self.home.inst.programs.clone());
        self.home.started();
        let (sender, new_platform) = (self.sender.clone(), self.new_platform);
        std::thread::spawn(move || {
            let mut platform = new_platform();
            // `--play` may have started it since the window opened
            if !platform.claim_instance(&key) || platform.game_running(&programs) {
                platform.bring_to_front(&programs);
                sender.send(Message::Ended(None));
                return;
            }
            let run = platform.run(&cmd);
            drop(platform); // its lock, before the button is live again
            sender.send(Message::Ended(Some(run)));
        });
    }

    fn close_game(&mut self) {
        // before its window is open there is nothing to ask: the button stays
        if self.platform.close_game(&self.home.inst.programs) {
            self.home.closing();
            let sender = self.sender.clone();
            std::thread::spawn(move || {
                std::thread::sleep(CLOSE_TIME);
                sender.send(Message::CloseLate);
            });
        }
    }

    /// Asks for a folder and imports the save in it, on a thread of its own: the window stays live.
    fn import(&mut self, window: &Arc<Window>) {
        if self.importing || self.home.locked() || self.platform.game_running(&self.home.inst.programs) {
            return;
        }
        self.importing = true;
        let (sender, parent) = (self.sender.clone(), window.clone());
        let (saves, backups) = (self.home.folders.saves.clone(), self.home.folders.backups.clone());
        std::thread::spawn(move || {
            let picked = rfd::FileDialog::new().set_parent(parent.as_ref()).pick_folder();
            sender.send(Message::Imported(picked.map(|dir| {
                let result = save_import::import(&dir, &saves, &backups);
                (dir, result)
            })));
        });
    }

    /// Puts this launcher among Steam's games, set to start the game at once (Big Picture has no mouse for the window).
    fn add_to_steam(&mut self) {
        let Ok(program) = std::env::current_exe() else { return };
        if self.importing {
            return;
        }
        self.importing = true;
        let (sender, found, dir) = (self.sender.clone(), self.platform.steam(), self.dir.clone());
        let name = self.home.texts.get(mtf_launcher_core::texts::TITLE);
        std::thread::spawn(move || {
            // Steam reads an icon out of a Windows program, not out of a Linux one
            let icon = if cfg!(windows) { program.clone() } else { dir.join("brand/logo-256.png") };
            let shortcut = Shortcut { name: name.clone(), program, icon, options: flow::PLAY };
            let mut draw = |size, to: &Path| cover::write(&dir, &name, size, to);
            sender.send(Message::Steam(steam::add(found.as_ref(), &shortcut, &mut draw)));
        });
    }

    /// Asks for an archive and adds the mods in it, as `import` does.
    fn add_mod(&mut self, window: &Arc<Window>) {
        if self.importing || self.home.locked() {
            return;
        }
        self.importing = true;
        let (sender, parent, dir) = (self.sender.clone(), window.clone(), self.home.folders.mods.clone());
        std::thread::spawn(move || {
            let picked = rfd::FileDialog::new().set_parent(parent.as_ref()).add_filter("zip", &["zip"]).pick_file();
            sender.send(Message::Added(picked.map(|file| {
                let result = player_mods::add(&file, &dir);
                (file, result)
            })));
        });
    }

    /// Asks for NVIDIA's DLSS 5 file and copies it beside the game, as `import` does.
    fn add_model(&mut self, window: &Arc<Window>) {
        let Some(dir) = self.home.libraries() else { return };
        if self.importing || self.home.locked() {
            return;
        }
        self.importing = true;
        let (sender, parent) = (self.sender.clone(), window.clone());
        std::thread::spawn(move || {
            let dialog = rfd::FileDialog::new().set_parent(parent.as_ref());
            let picked = dialog.add_filter(neural_model::FILE, &["dll"]).pick_file();
            sender.send(Message::Model(picked.map(|file| {
                let result = neural_model::add(&file, &dir);
                (file, result)
            })));
        });
    }

    fn act(&mut self, action: Action, window: &Arc<Window>) {
        match action {
            Action::Play => self.play(),
            Action::Show => {
                // it waits for a window still opening
                let (programs, new_platform) = (self.home.inst.programs.clone(), self.new_platform);
                std::thread::spawn(move || new_platform().bring_to_front(&programs));
            }
            Action::CloseGame => self.close_game(),
            Action::EndGame => {
                self.home.ended_by_force();
                self.platform.end_game(&self.home.inst.programs);
            }
            Action::Choose(key, value) => self.home.choose(key, &value),
            Action::Restore(page) => self.home.restore(page),
            Action::Dismiss => self.home.notice = None,
            Action::Import => self.import(window),
            Action::AddToSteam => self.add_to_steam(),
            Action::DismissImport => self.home.import = None,
            Action::LookAtMods => self.home.look_at_mods(),
            Action::TurnMod(name, on) => self.home.turn_mod(&name, on),
            Action::AddMod => self.add_mod(window),
            Action::AddModel => self.add_model(window),
            Action::Copy(text) => self.copy(text),
            Action::Open(folder) => open_folder(&folder),
            Action::Setup => {
                let started = Command::new(self.home.inst.root.join(SETUP)).current_dir(&self.home.inst.root).spawn();
                self.leaving.ended = started.is_ok();
            }
        }
    }

    fn copy(&mut self, text: String) {
        if self.clipboard.is_none() {
            self.clipboard = arboard::Clipboard::new().ok();
        }
        if let Some(clipboard) = &mut self.clipboard {
            let _ = clipboard.set_text(text); // another program may hold the clipboard: the text stays on the screen
        }
    }
}

impl<P: Platform + 'static> Client for Launcher<P> {
    type Message = Message;

    fn title(&self) -> String {
        self.home.texts.get(mtf_launcher_core::texts::TITLE)
    }

    fn language(&self) -> String {
        self.home.texts.language.into()
    }

    fn draw(&mut self, ui: &mut egui::Ui, assets: &Appearance, window: &Arc<Window>) {
        if let Some(action) = self.screen.draw(ui, &self.home, assets) {
            self.act(action, window);
            ui.ctx().request_repaint();
        }
    }

    fn message(&mut self, message: Message) {
        match message {
            Message::CloseLate => self.home.close_is_late(),
            Message::Imported(result) => {
                self.importing = false;
                self.leaving.done(matches!(result, Some((_, Err(_)))));
                if let Some((dir, result)) = result {
                    self.home.imported(&dir, result);
                }
            }
            Message::Steam(result) => {
                self.importing = false;
                self.leaving.done(result.is_err());
                self.home.added_to_steam(result);
            }
            Message::Added(result) => {
                self.importing = false;
                self.leaving.done(matches!(result, Some((_, Err(_)))));
                if let Some((file, result)) = result {
                    self.home.mod_added(&file, result);
                }
            }
            Message::Model(result) => {
                self.importing = false;
                self.leaving.done(matches!(result, Some((_, Err(_)))));
                if let Some((file, result)) = result {
                    self.home.model_added(&file, result);
                }
            }
            Message::Ended(run) => {
                match run {
                    Some(run) => self.home.ended(&run),
                    None => self.home.not_started(),
                }
                self.leaving.done(self.home.notice.is_some());
            }
        }
    }

    fn close(&mut self) {
        self.leaving.close(self.home.locked() || self.importing);
    }

    fn finished(&self) -> bool {
        self.leaving.ended
    }

    fn visible(&self) -> bool {
        !self.leaving.hidden
    }
}

/// Opens the folder in the system's file manager, made first when the game has not yet.
fn open_folder(folder: &Path) {
    let _ = std::fs::create_dir_all(folder);
    let _ = Command::new(if cfg!(windows) { "explorer.exe" } else { "xdg-open" }).arg(folder).spawn();
}

fn home(platform: &impl Platform, dir: &Path) -> Home {
    let (inst, found) = flow::locate(platform, dir);
    let folders = folders::find(&inst, |name| platform.env(name), |p| platform.is_file(p));
    Home::new(inst, found, folders, platform.ui_languages())
}

fn screen_of(home: &Home, platform: &impl Platform) -> Screen {
    Screen::new(home.inst.root.join(SETUP).is_file(), platform.reaches_the_window())
}

/// The pictures' size: the window's own at its start.
const SIZE: (usize, usize) = (1100, 700);

/// Runs the window; `dir`, the launcher's folder, has `fonts/` and `brand/`. The launcher's exit code, or why there can be no window here.
pub fn run<P: Platform + 'static>(mut platform: P, new_platform: fn() -> P, dir: &Path) -> Result<i32, Error> {
    if let Some(path) = platform.env(CAPTURE_ENV) {
        return capture(&platform, dir, &PathBuf::from(path)).map(|()| 0);
    }
    let home = home(&platform, dir);
    let first = platform.claim_instance(&install::window_key(&home.inst));
    if platform.game_running(&home.inst.programs) {
        platform.bring_to_front(&home.inst.programs);
        return Ok(0);
    }
    if !first {
        platform.bring_to_front(&std::env::current_exe().into_iter().collect::<Vec<_>>());
        return Ok(0);
    }
    let screen = screen_of(&home, &platform);
    desktop::run(dir, |sender| Launcher {
        home,
        screen,
        platform,
        new_platform,
        sender,
        dir: dir.into(),
        leaving: Leaving::default(),
        importing: false,
        clipboard: None,
    })?;
    Ok(0)
}

fn capture(platform: &impl Platform, dir: &Path, to: &Path) -> Result<(), Error> {
    let (home, mut screen) = match platform.env(DEMO_ENV).and_then(|s| s.into_string().ok()) {
        Some(state) => {
            let (language, name) = state.split_once('/').unwrap_or(("en", &state));
            demo::state(name, language).ok_or_else(|| Error::System(demo::STATES.join(", ")))?
        }
        None => {
            let home = home(platform, dir);
            let screen = screen_of(&home, platform);
            (home, screen)
        }
    };
    let frame = picture::render(dir, home.texts.language, SIZE, |ui, assets| {
        screen.draw(ui, &home, assets);
    })?;
    picture::save(&frame, to)
}

#[cfg(test)]
mod tests {
    use super::*;
    use mtf_launcher_core::texts::languages;
    use mtf_ui::{check, picture::input};

    fn build() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../build")
    }

    #[test]
    fn closing_waits_for_what_runs_and_comes_back_for_a_failure() {
        let after = |busy: bool, over: &[bool]| {
            let mut l = Leaving::default();
            l.close(busy);
            over.iter().for_each(|failed| l.done(*failed));
            (l.hidden, l.ended)
        };
        assert_eq!(after(false, &[]), (false, true));
        assert_eq!(after(true, &[]), (true, false));
        assert_eq!(after(true, &[false]), (false, true));
        assert_eq!(after(true, &[true]), (false, false));
        let mut open = Leaving::default();
        open.done(false);
        assert!(!open.ended && !open.hidden);
    }

    #[test]
    fn every_state_fits_in_every_language_and_size() {
        let ctx = egui::Context::default();
        let assets = Appearance::load(&ctx, &build()).unwrap();
        for lang in languages() {
            assets.language(&ctx, lang);
            for (w, h) in [(960, 600), (1100, 700), (1920, 1080)] {
                for name in demo::STATES {
                    let (home, mut screen) = demo::state(name, lang).unwrap();
                    let mut out = ctx.run_ui(input(w, h, 1.), |ui| {
                        screen.draw(ui, &home, &assets);
                    });
                    out.textures_delta.clear();
                    let viewport = egui::Rect::from_min_size(egui::Pos2::ZERO, egui::vec2(w as f32, h as f32));
                    let what = format!("{lang}/{name} {w}x{h}");
                    let seen = check::layout(&what, &out, viewport, true);
                    for word in ["play", "saves", "logs", "folder", "import"] {
                        let text = home.text(word);
                        assert!(
                            screen.page.is_some() || screen.mods || seen.contains(&text.as_str()),
                            "{what}: no {text:?}"
                        );
                    }
                }
            }
        }
    }

    /// The pictures of the documents are what the window draws now.
    #[test]
    fn the_documents_pictures_match() {
        for lang in ["en", "pt-BR"] {
            for name in demo::STATES {
                let frame = draw(name, lang).unwrap();
                let path = build().join(format!("../docs/images/launcher/{lang}-{name}.png"));
                let (_, expected) = mtf_ui::appearance::read_png(&path).unwrap();
                assert!(frame.rgb() == expected, "{} differs", path.display());
            }
        }
    }

    fn draw(name: &str, lang: &str) -> Result<mtf_ui::raster::Frame, Error> {
        let (home, mut screen) = demo::state(name, lang).unwrap();
        picture::render(&build(), lang, SIZE, |ui, assets| {
            screen.draw(ui, &home, assets);
        })
    }
}
