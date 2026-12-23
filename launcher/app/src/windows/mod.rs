//! The Windows platform of the launcher (`mtf_launcher_core::platform::Platform`).
//!
//! `MTF_LAUNCHER_QUIET=1` (tests and automated runs): messages go to standard error instead of a message box, and the
//! window a second launcher would bring to the front is only named there, so a test never takes the keyboard from
//! whoever uses the PC.
//! doc: docs/dev/reference/launcher.md#the-windows-platform

mod handle;
mod job;
mod process;
mod system;
mod window;

use std::collections::HashSet;
use std::ffi::OsString;
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use mtf_launcher_core::command::GameCommand;
use mtf_launcher_core::cpu;
use mtf_launcher_core::platform::{Ended, Platform, Run};
use mtf_launcher_core::steam::Steam;
use windows_sys::Win32::System::Threading::CREATE_NO_WINDOW;
use windows_sys::Win32::UI::WindowsAndMessaging::AllowSetForegroundWindow;

use crate::portable;
use handle::Handle;
use job::Job;
use process::Process;
use system::Instance;

/// The variable that makes the launcher quiet (above).
pub const QUIET_ENV: &str = "MTF_LAUNCHER_QUIET";
/// How long a second launcher waits for the game's window (the game opens it a few seconds into its start).
const WINDOW_WAIT: Duration = Duration::from_secs(20);
/// How long it waits for the game's process to appear before giving up (the first launcher may still be starting it).
const PROCESS_GRACE: Duration = Duration::from_secs(3);
const POLL: Duration = Duration::from_millis(250);

pub struct Windows {
    quiet: bool,
    /// The one-instance lock, held until the launcher ends.
    _lock: Option<Handle>,
}

impl Windows {
    pub fn new() -> Windows {
        Windows { quiet: std::env::var_os(QUIET_ENV).is_some_and(|v| v == "1"), _lock: None }
    }
}

impl Platform for Windows {
    fn ui_languages(&self) -> Vec<String> {
        system::ui_languages()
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

    fn claim_instance(&mut self, key: &str) -> bool {
        match system::claim(key) {
            Instance::Only(lock) => {
                self._lock = lock;
                true
            }
            Instance::Another => false,
        }
    }

    fn game_running(&self, programs: &[PathBuf]) -> bool {
        process::running(programs).is_some()
    }

    fn bring_to_front(&mut self, programs: &[PathBuf]) {
        let start = Instant::now();
        loop {
            if let Some((hwnd, pid)) = window::find(programs) {
                if self.quiet {
                    eprintln!("launcher: the window of the game's process {pid} would come to the front");
                } else {
                    window::bring(hwnd);
                }
                return;
            }
            let waited = start.elapsed();
            if waited > WINDOW_WAIT || (waited > PROCESS_GRACE && process::running(programs).is_none()) {
                return;
            }
            std::thread::sleep(POLL);
        }
    }

    fn run(&mut self, command: &GameCommand) -> Run {
        let job = Job::with_launcher();
        // The game is a console program: with no window for its console (the launcher has none to share), and none
        // for a run it restarts, which inherits that console.
        let mut child = match portable::command(command).creation_flags(CREATE_NO_WINDOW).spawn() {
            Ok(child) => child,
            Err(e) => {
                job.inspect(Job::release);
                return Run::StartFailed(e.to_string());
            }
        };
        let first_pid = child.id();
        // The launcher was started by the program in front (Explorer): it hands that right to the game, whose window
        // then opens in front as one the player started (window.md#the-focus).
        // SAFETY: a plain call with a process id.
        unsafe { AllowSetForegroundWindow(first_pid) };
        let reader = portable::read_in_background(&mut child);
        let mut code = portable::code_of(child.wait());
        let mut pid = first_pid;
        if let Some(job) = &job {
            // A run the game restarted (its settings menu) is in the job, with the same program: wait for it, and for
            // any after it. The job holds others that are not the game: the console host Windows starts for it
            // (conhost.exe), which ends with its last console program.
            let game = [command.program.clone()];
            let mut done = HashSet::from([first_pid]);
            let is_game = |p: &Process| job.holds(p) && process::runs_one_of(p, &game);
            while let Some((next, p)) =
                job.others(&done).into_iter().find_map(|id| Process::open(id).filter(is_game).map(|p| (id, p)))
            {
                p.wait();
                done.insert(next);
                pid = next;
                code = p.exit_code().map_or(-1, i64::from);
            }
            job.release();
        }
        Run::Ended(Ended { code, pid, first_pid, report: portable::report_of(reader) })
    }

    fn reaches_the_window(&self) -> bool {
        true
    }

    fn close_game(&self, programs: &[PathBuf]) -> bool {
        window::find(programs).is_some_and(|(hwnd, _)| window::close(hwnd))
    }

    fn end_game(&self, programs: &[PathBuf]) {
        // a restarted run is a second process of the same program
        while let Some(pid) = process::running(programs) {
            if !process::end(pid) {
                return;
            }
        }
    }

    fn steam(&self) -> Option<Steam> {
        let dir = system::steam_dir()?;
        let running = process::running(&[dir.join("steam.exe")]).is_some();
        Some(Steam { dir, running })
    }

    fn tell(&mut self, title: &str, text: &str) {
        if self.quiet {
            eprintln!("{title}: {text}");
        } else {
            system::message_box(title, text);
        }
    }
}
