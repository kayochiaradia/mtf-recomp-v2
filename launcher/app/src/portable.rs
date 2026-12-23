//! What the launcher does with std alone, on any system: starting the game and reading its report (Windows' platform
//! uses these too), and a whole platform for the systems without one of their own (Linux until it has its own).
//! The portable platform keeps one instance with a file lock, finds no running game started another way,
//! brings no window forward, does not follow a restarted run, and says its messages on standard error.
//! doc: docs/dev/reference/launcher.md#the-platform-seam

use std::ffi::OsString;
use std::fs::File;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::thread::JoinHandle;

use mtf_launcher_core::command::GameCommand;
use mtf_launcher_core::output::{Report, read_report};
use mtf_launcher_core::platform::{Ended, Platform, Run};
use mtf_launcher_core::steam::Steam;
use mtf_launcher_core::{cpu, texts};

/// The game's process as the launcher starts it: its arguments and working folder, no input, its output dropped,
/// its standard error to the launcher (read to its end by [`read_in_background`], so the game never waits on it).
pub fn command(cmd: &GameCommand) -> Command {
    let mut c = Command::new(&cmd.program);
    c.args(&cmd.args).current_dir(&cmd.cwd).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::piped());
    c
}

/// Reads the child's standard error on a thread of its own until every process holding it has ended.
pub fn read_in_background(child: &mut Child) -> Option<JoinHandle<Report>> {
    let stream = child.stderr.take()?;
    std::thread::Builder::new().name("game-report".into()).spawn(move || read_report(stream)).ok()
}

/// The reader's report, or an empty one when the reader could not run.
pub fn report_of(reader: Option<JoinHandle<Report>>) -> Report {
    reader.and_then(|h| h.join().ok()).unwrap_or_default()
}

/// An exit status's code as the report carries it; a run ended by a signal (no code) counts as 128 + the signal, as
/// shells count it; neither known: -1.
pub fn code_of(status: std::io::Result<std::process::ExitStatus>) -> i64 {
    let Ok(status) = status else { return -1 };
    #[cfg(windows)]
    let code = status.code().map(|c| i64::from(c as u32));
    #[cfg(unix)]
    let code = {
        use std::os::unix::process::ExitStatusExt;
        status.code().map(i64::from).or_else(|| status.signal().map(|s| 128 + i64::from(s)))
    };
    #[cfg(not(any(windows, unix)))]
    let code = status.code().map(i64::from);
    code.unwrap_or(-1)
}

#[cfg_attr(windows, expect(dead_code, reason = "Windows has its own platform; this one is compiled to stay checked"))]
pub struct Portable {
    lock: Option<File>,
}

#[cfg_attr(windows, expect(dead_code, reason = "see Portable"))]
impl Portable {
    pub fn new() -> Portable {
        Portable { lock: None }
    }
}

impl Platform for Portable {
    fn ui_languages(&self) -> Vec<String> {
        texts::posix_languages(|name| std::env::var(name).ok())
    }

    fn cpu_level(&self) -> u8 {
        cpu::level()
    }

    fn env(&self, name: &str) -> Option<OsString> {
        std::env::var_os(name).filter(|v| !v.is_empty())
    }

    fn is_file(&self, path: &Path) -> bool {
        path.is_file()
    }

    /// A lock on a file named by the key in the system's temporary folder, held while the launcher lives.
    fn claim_instance(&mut self, key: &str) -> bool {
        let Ok(file) = File::create(std::env::temp_dir().join(format!("{key}.lock"))) else {
            return true; // no lock to take: one instance cannot be told, the game starts
        };
        match file.try_lock() {
            Ok(()) => {
                self.lock = Some(file);
                true
            }
            Err(_) => false,
        }
    }

    fn game_running(&self, _: &[PathBuf]) -> bool {
        false
    }

    fn bring_to_front(&mut self, _: &[PathBuf]) {}

    fn run(&mut self, command: &GameCommand) -> Run {
        let mut child = match self::command(command).spawn() {
            Ok(child) => child,
            Err(e) => return Run::StartFailed(e.to_string()),
        };
        let reader = read_in_background(&mut child);
        let code = code_of(child.wait());
        let pid = child.id();
        Run::Ended(Ended { code, pid, first_pid: pid, report: report_of(reader) })
    }

    fn reaches_the_window(&self) -> bool {
        false
    }

    fn close_game(&self, _: &[PathBuf]) -> bool {
        false
    }

    fn end_game(&self, _: &[PathBuf]) {}

    /// Steam's folder under the user's home, its own or the Flatpak's; it writes its process beside itself.
    fn steam(&self) -> Option<Steam> {
        let home = PathBuf::from(self.env("HOME")?);
        let found = [
            (".steam/steam", ".steam/steam.pid"),
            (".local/share/Steam", ".steam/steam.pid"),
            (
                ".var/app/com.valvesoftware.Steam/.local/share/Steam",
                ".var/app/com.valvesoftware.Steam/.steam/steam.pid",
            ),
        ];
        let (dir, pid) = found.iter().find(|(dir, _)| home.join(dir).join("userdata").is_dir())?;
        // the number stays there when Steam ends badly, and another program may have it by then
        let running = std::fs::read_to_string(home.join(pid)).is_ok_and(|pid| {
            std::fs::read_to_string(format!("/proc/{}/comm", pid.trim())).is_ok_and(|name| name.starts_with("steam"))
        });
        Some(Steam { dir: home.join(dir), running })
    }

    fn tell(&mut self, title: &str, text: &str) {
        eprintln!("{title}: {text}");
    }
}
