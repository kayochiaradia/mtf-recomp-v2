//! The launcher from start to end, over a platform: find the game, keep one instance, start it, watch it, tell the
//! player when it went wrong. Returns the launcher's exit code.
//! doc: docs/dev/reference/launcher.md#what-it-does

use std::ffi::OsString;
use std::path::Path;

use crate::command;
use crate::cpu;
use crate::install::{self, Found, Installation};
use crate::platform::{Platform, Run};
use crate::report::{self, EXIT_CPU, EXIT_NO_GAME, EXIT_START_FAILED, Message};
use crate::texts::{self, Texts};

/// What a start of the launcher asks for.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Start {
    /// A double-click: the window.
    Window,
    /// The game at once, with these arguments.
    Game(Vec<OsString>),
}

/// Starts the game without the window (a shortcut, the RecompLauncher).
pub const PLAY: &str = "--play";

/// `--play`, or any option of the game, starts it at once; nothing else opens the window.
pub fn start(args: &[OsString]) -> Start {
    match args {
        [] => Start::Window,
        [first, rest @ ..] if first == PLAY => Start::Game(rest.to_vec()),
        _ => Start::Game(args.to_vec()),
    }
}

/// Runs the game from the launcher that sits in `launcher_dir` with the player's arguments `extra` (given to the game
/// unchanged).
pub fn run(p: &mut impl Platform, launcher_dir: &Path, extra: &[OsString]) -> i32 {
    let t = Texts::new(texts::choose(&p.ui_languages()));
    let (inst, found) = locate(p, launcher_dir);
    let program = match found {
        Found::Game { program } => program,
        Found::NoGame => return tell(p, report::no_game(&t, &inst), EXIT_NO_GAME),
        Found::CpuCannot { .. } => return tell(p, report::cpu_cannot(&t), EXIT_CPU),
    };
    // one instance: another launcher of this installation, or its game started some other way, is brought forward
    if !p.claim_instance(&install::instance_key(&inst)) || p.game_running(&inst.programs) {
        p.bring_to_front(&inst.programs);
        return 0;
    }
    let cmd = command::build(&inst, &program, extra, |name| p.env(name).is_some());
    match p.run(&cmd) {
        Run::StartFailed(reason) => tell(p, report::start_failed(&t, &reason), EXIT_START_FAILED),
        Run::Ended(end) => {
            let code = i32::try_from(end.code).unwrap_or(end.code as u32 as i32);
            match report::ended(&t, &inst, &end) {
                Some(m) => tell(p, m, code),
                None => code,
            }
        }
    }
}

/// The installation of the launcher in `launcher_dir`, and what this PC can run of it.
pub fn locate(p: &impl Platform, launcher_dir: &Path) -> (Installation, Found) {
    let test_level = p.env(cpu::TEST_LEVEL_ENV);
    let level = cpu::effective(p.cpu_level(), test_level.as_ref().and_then(|v| v.to_str()));
    install::find(launcher_dir, level, |f| p.is_file(f))
}

fn tell(p: &mut impl Platform, m: Message, code: i32) -> i32 {
    p.tell(&m.title, &m.text);
    code
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::command::GameCommand;
    use crate::output::read_report;
    use crate::platform::Ended;
    use std::collections::HashSet;
    use std::path::PathBuf;

    /// A platform that answers from a script and writes down what was asked of it.
    #[derive(Default)]
    struct Script {
        languages: Vec<String>,
        level: u8,
        env: Vec<(String, String)>,
        files: HashSet<PathBuf>,
        other_launcher: bool,
        game_running: bool,
        run: Option<Run>,
        // what happened
        brought: Vec<PathBuf>,
        started: Option<GameCommand>,
        told: Vec<(String, String)>,
    }

    impl Platform for Script {
        fn ui_languages(&self) -> Vec<String> {
            self.languages.clone()
        }
        fn cpu_level(&self) -> u8 {
            self.level
        }
        fn env(&self, name: &str) -> Option<OsString> {
            self.env.iter().find(|(k, _)| k == name).map(|(_, v)| v.into())
        }
        fn is_file(&self, path: &Path) -> bool {
            self.files.contains(path)
        }
        fn steam(&self) -> Option<crate::steam::Steam> {
            None
        }
        fn claim_instance(&mut self, key: &str) -> bool {
            assert!(key.starts_with("MTF-Recomp-launcher-"));
            !self.other_launcher
        }
        fn game_running(&self, _: &[PathBuf]) -> bool {
            self.game_running
        }
        fn bring_to_front(&mut self, programs: &[PathBuf]) {
            self.brought = programs.to_vec();
        }
        fn run(&mut self, command: &GameCommand) -> Run {
            self.started = Some(command.clone());
            self.run.take().unwrap()
        }
        fn reaches_the_window(&self) -> bool {
            false
        }
        fn close_game(&self, _: &[PathBuf]) -> bool {
            false
        }
        fn end_game(&self, _: &[PathBuf]) {}
        fn tell(&mut self, title: &str, text: &str) {
            self.told.push((title.into(), text.into()));
        }
    }

    fn exe() -> PathBuf {
        let folder =
            if cfg!(windows) { install::BUILD_FOLDER.to_string() } else { format!("linux-{}", install::BUILD_FOLDER) };
        PathBuf::from("r").join("build").join("bin").join(folder).join(install::GAME_PROGRAM)
    }

    fn checkout(built: bool) -> Script {
        let mut files: HashSet<PathBuf> = built.then(exe).into_iter().collect();
        files.insert(PathBuf::from("r/ARCHITECTURE.md"));
        Script { languages: vec!["en-US".into()], level: 3, files, ..Script::default() }
    }

    fn ended(code: i64, stderr: &str) -> Run {
        Run::Ended(Ended { code, pid: 1, first_pid: 1, report: read_report(stderr.as_bytes()) })
    }

    #[test]
    fn only_a_start_without_arguments_opens_the_window() {
        let os = |list: &[&str]| list.iter().map(OsString::from).collect::<Vec<_>>();
        assert_eq!(start(&[]), Start::Window);
        assert_eq!(start(&os(&["--play"])), Start::Game(vec![]));
        assert_eq!(start(&os(&["--play", "--fullscreen"])), Start::Game(os(&["--fullscreen"])));
        assert_eq!(start(&os(&["--gpu", "null"])), Start::Game(os(&["--gpu", "null"])));
    }

    #[test]
    fn a_normal_game_starts_and_says_nothing() {
        let mut p = checkout(true);
        p.run = Some(ended(0, ""));
        assert_eq!(run(&mut p, Path::new("r/build"), &[OsString::from("--fullscreen")]), 0);
        let cmd = p.started.unwrap();
        assert_eq!(cmd.program, exe());
        assert_eq!(cmd.args.first(), Some(&OsString::from("--gpu")));
        assert_eq!(cmd.args.last(), Some(&OsString::from("--fullscreen")));
        assert!(p.told.is_empty());
    }

    #[test]
    fn the_test_level_makes_the_processor_too_old() {
        let mut p = checkout(true);
        p.env.push((cpu::TEST_LEVEL_ENV.into(), "2".into()));
        assert_eq!(run(&mut p, Path::new("r/build"), &[]), EXIT_CPU);
        assert!(p.started.is_none());
        assert_eq!(p.told[0].1, Texts::new("en").get(texts::CPU_TOO_OLD));
    }

    #[test]
    fn a_failure_is_told_in_the_players_language_and_its_code_returned() {
        let mut p = checkout(true);
        p.languages = vec!["pt-BR".into()];
        p.run = Some(ended(70, "fatal: x\n"));
        assert_eq!(run(&mut p, Path::new("r/build"), &[]), 70);
        let (title, text) = &p.told[0];
        assert_eq!(title, "MTF Recomp");
        assert!(text.starts_with(&Texts::new("pt-BR").get("launcher.exit.70")));
    }

    #[test]
    fn nothing_to_start_is_told_and_nothing_starts() {
        let mut p = checkout(false);
        assert_eq!(run(&mut p, Path::new("r/build"), &[]), EXIT_NO_GAME);
        assert!(p.started.is_none() && p.told.len() == 1);
        let mut p = checkout(true);
        p.level = 2;
        assert_eq!(run(&mut p, Path::new("r/build"), &[]), EXIT_CPU);
        assert!(p.started.is_none());
    }

    #[test]
    fn a_second_launcher_brings_the_game_forward() {
        let mut p = checkout(true);
        p.other_launcher = true;
        assert_eq!(run(&mut p, Path::new("r/build"), &[]), 0);
        assert!(p.started.is_none() && p.told.is_empty());
        assert_eq!(p.brought, vec![exe()]);
        let mut p = checkout(true);
        p.game_running = true;
        assert_eq!(run(&mut p, Path::new("r/build"), &[]), 0);
        assert!(p.started.is_none() && !p.brought.is_empty());
    }

    #[test]
    fn a_refused_start_is_told() {
        let mut p = checkout(true);
        p.run = Some(Run::StartFailed("access is denied".into()));
        assert_eq!(run(&mut p, Path::new("r/build"), &[]), EXIT_START_FAILED);
        assert!(p.told[0].1.contains("access is denied"));
    }

    #[test]
    fn a_crash_code_comes_back_as_the_same_32_bits() {
        let mut p = checkout(true);
        p.run = Some(ended(0xC000_0005, ""));
        assert_eq!(run(&mut p, Path::new("r/build"), &[]) as u32, 0xC000_0005);
    }
}
