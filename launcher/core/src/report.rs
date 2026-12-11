//! Telling the player what happened: the message for each way a launch can fail, in their language, with the exit
//! code's meaning from the runtime's table (`docs/dev/reference/build.md#running`) and where the run's log is.
//! A normal end says nothing.
//! doc: docs/dev/reference/launcher.md#messages

use std::path::Path;

use crate::install::{Installation, Layout, oldest_level};
use crate::platform::Ended;
use crate::texts::{self, Texts};

/// The codes of the runtime's table but 0, each with its text `launcher.exit.<code>` (a test reads the table).
pub const EXIT_CODES: [i64; 20] = [1, 2, 3, 4, 5, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84];

/// The launcher's own exit codes, past the runtime's (a launcher that started the game ends with the game's code).
pub const EXIT_NO_GAME: i32 = 100;
pub const EXIT_CPU: i32 = 101;
pub const EXIT_START_FAILED: i32 = 102;

/// A message box's contents.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Message {
    pub title: String,
    pub text: String,
}

fn message(t: &Texts, parts: Vec<String>) -> Message {
    Message { title: t.get(texts::TITLE), text: parts.join("\n\n") }
}

/// A path as the system writes it (the runtime joins its folders with `/`).
fn shown(p: &str) -> String {
    if cfg!(windows) { p.replace('/', "\\") } else { p.to_string() }
}

fn shown_path(p: &Path) -> String {
    shown(&p.to_string_lossy())
}

/// None of the installation's programs is there.
pub fn no_game(t: &Texts, inst: &Installation) -> Message {
    let text = match inst.layout {
        Layout::Dev => {
            let paths: Vec<String> = inst.programs.iter().map(|p| shown_path(p)).collect();
            t.fill(texts::NO_GAME_DEV, &[("paths", &paths.join(", "))])
        }
        Layout::Installed => {
            let path = inst.programs.first().map(|p| shown_path(p)).unwrap_or_default();
            t.fill(texts::NO_GAME_INSTALLED, &[("path", &path)])
        }
    };
    message(t, vec![text])
}

/// No built program runs on this processor (`install::Found::CpuCannot`).
pub fn cpu_cannot(t: &Texts, level: u8, built: &Path) -> Message {
    let text = if level < oldest_level() {
        t.get(texts::CPU_TOO_OLD)
    } else {
        t.fill(texts::CPU_NEEDS_NOAVX2, &[("path", &shown_path(built))])
    };
    message(t, vec![text])
}

/// The system refused to start the program.
pub fn start_failed(t: &Texts, reason: &str) -> Message {
    message(t, vec![t.fill(texts::START_FAILED, &[("reason", reason)])])
}

/// The code as the player can look it up: a Windows crash code is also given in hexadecimal (0xC0000005).
pub fn code_text(code: i64) -> String {
    if code > 0xFFFF && code <= i64::from(u32::MAX) { format!("{code} (0x{code:08X})") } else { code.to_string() }
}

/// What the player is told when the game has ended: nothing after a normal end (code 0).
pub fn ended(t: &Texts, inst: &Installation, end: &Ended) -> Option<Message> {
    if end.code == 0 {
        return None;
    }
    // the report is the started run's; a run it restarted reported elsewhere
    let r = end.pid == end.first_pid;
    let report = &end.report;
    let cause = if r && end.code == 2 && report.vulkan.is_some() {
        t.get(texts::CAUSE_VULKAN)
    } else if r && end.code == 2 && report.no_data {
        t.get(match inst.layout {
            Layout::Dev => texts::CAUSE_NOT_PREPARED_DEV,
            Layout::Installed => texts::CAUSE_NOT_PREPARED_INSTALLED,
        })
    } else if EXIT_CODES.contains(&end.code) {
        t.get(&format!("{}{}", texts::EXIT_PREFIX, end.code))
    } else {
        t.get(texts::EXIT_OTHER)
    };
    let mut parts = vec![cause];
    if let Some(detail) = report.detail().filter(|_| r) {
        parts.push(t.fill(texts::DETAIL, &[("text", detail)]));
    }
    parts.push(t.fill(texts::CODE, &[("code", &code_text(end.code))]));
    parts.push(match (&report.log, r) {
        (Some(log), true) => t.fill(texts::LOG, &[("path", &shown(log))]),
        (Some(log), false) => {
            let folder = log.rfind(['/', '\\']).map_or(log.as_str(), |at| &log[..at]);
            t.fill(texts::LOG_RUN, &[("pid", &end.pid.to_string()), ("folder", &shown(folder))])
        }
        (None, _) => t.get(texts::LOG_NONE),
    });
    Some(message(t, parts))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::output::read_report;
    use std::path::PathBuf;

    fn dev() -> Installation {
        let programs = vec![PathBuf::from("r/build/bin/avx2/x.exe"), PathBuf::from("r/build/bin/noavx2/x.exe")];
        Installation { layout: Layout::Dev, root: PathBuf::from("r"), programs, marked: false }
    }

    fn installed() -> Installation {
        let programs = vec![PathBuf::from("g/x.exe")];
        Installation { layout: Layout::Installed, root: PathBuf::from("g"), programs, marked: true }
    }

    fn end(code: i64, stderr: &str) -> Ended {
        Ended { code, pid: 7, first_pid: 7, report: read_report(stderr.as_bytes()) }
    }

    const START: &str =
        "mtf-recomp avx2 build (x86-64-v3; this CPU x86-64-v3), log C:/m/build/logs/boot-1-avx2-7.log\n";

    #[test]
    fn a_normal_end_says_nothing() {
        let en = Texts::new("en");
        assert_eq!(ended(&en, &dev(), &end(0, START)), None);
    }

    #[test]
    fn a_failure_says_its_meaning_the_detail_the_code_and_the_log() {
        let en = Texts::new("en");
        let m = ended(&en, &dev(), &end(78, &format!("{START}kernel: process exit 78: guest memory fault\n"))).unwrap();
        assert_eq!(m.title, "MTF Recomp");
        let parts: Vec<&str> = m.text.split("\n\n").collect();
        assert_eq!(parts[0], en.get("launcher.exit.78"));
        assert_eq!(parts[1], en.fill(texts::DETAIL, &[("text", "guest memory fault")]));
        assert_eq!(parts[2], en.fill(texts::CODE, &[("code", "78")]));
        assert_eq!(parts[3], en.fill(texts::LOG, &[("path", &shown("C:/m/build/logs/boot-1-avx2-7.log"))]));
    }

    #[test]
    fn missing_vulkan_and_missing_data_have_their_own_messages() {
        let en = Texts::new("en");
        let vk = ended(&en, &dev(), &end(2, &format!("{START}--gpu vulkan: no Vulkan loader on this PC\n"))).unwrap();
        assert!(vk.text.starts_with(&en.get(texts::CAUSE_VULKAN)));
        assert!(vk.text.contains("no Vulkan loader on this PC"));
        let data = format!("{START}kernel: process exit 2: the game's main.npdm cannot be read (run x)\n");
        let m = ended(&en, &dev(), &end(2, &data)).unwrap();
        assert!(m.text.starts_with(&en.get(texts::CAUSE_NOT_PREPARED_DEV)));
        let m = ended(&en, &installed(), &end(2, &data)).unwrap();
        assert!(m.text.starts_with(&en.get(texts::CAUSE_NOT_PREPARED_INSTALLED)));
        // another code 2 keeps the table's meaning and the game's own words
        let m = ended(&en, &dev(), &end(2, &format!("{START}mtf-recomp: unknown argument --x\n"))).unwrap();
        assert!(m.text.starts_with(&en.get("launcher.exit.2")) && m.text.contains("unknown argument --x"));
    }

    #[test]
    fn an_unknown_code_and_a_crash_code() {
        let en = Texts::new("en");
        let m = ended(&en, &dev(), &end(0xC000_0005, "")).unwrap();
        assert!(m.text.starts_with(&en.get(texts::EXIT_OTHER)));
        assert!(m.text.contains("3221225477 (0xC0000005)"));
        assert!(m.text.ends_with(&en.get(texts::LOG_NONE)));
        assert_eq!(code_text(3), "3");
    }

    #[test]
    fn a_restarted_run_names_its_own_log() {
        let en = Texts::new("en");
        let mut e = end(3, &format!("{START}kernel: process exit 0: restarted from the settings menu\n"));
        e.pid = 9;
        let m = ended(&en, &dev(), &e).unwrap();
        assert!(!m.text.contains("restarted"), "the first run's words are not the restarted run's");
        let log = en.fill(texts::LOG_RUN, &[("pid", "9"), ("folder", &shown("C:/m/build/logs"))]);
        assert!(m.text.ends_with(&log), "{}", m.text);
    }

    #[test]
    fn the_start_problems() {
        let pt = Texts::new("pt-BR");
        let m = no_game(&pt, &dev());
        let paths = format!("{}, {}", shown("r/build/bin/avx2/x.exe"), shown("r/build/bin/noavx2/x.exe"));
        assert_eq!(m.text, pt.fill(texts::NO_GAME_DEV, &[("paths", &paths)]));
        assert_eq!(no_game(&pt, &installed()).text, pt.fill(texts::NO_GAME_INSTALLED, &[("path", &shown("g/x.exe"))]));
        let built = PathBuf::from("r/build/bin/avx2/x.exe");
        assert_eq!(cpu_cannot(&pt, 1, &built).text, pt.get(texts::CPU_TOO_OLD));
        assert!(cpu_cannot(&pt, 2, &built).text.contains(&shown("r/build/bin/avx2/x.exe")));
        assert!(start_failed(&pt, "access denied").text.contains("access denied"));
    }

    /// EXIT_CODES are the codes of build.md's table (`### Running`) but 0; a range "72-74" is each of its codes.
    #[test]
    fn the_codes_are_the_runtimes_table() {
        let doc = std::fs::read_to_string(crate::repo_file("docs/dev/reference/build.md")).unwrap();
        let table = doc.split("### Running").nth(1).and_then(|s| s.split("\n### ").next()).unwrap();
        let mut codes: Vec<i64> = Vec::new();
        for row in table.lines().filter(|l| l.starts_with("| ") && !l.starts_with("| Code")) {
            let cell = row.split('|').nth(1).unwrap().trim();
            let (a, b) = cell.split_once('-').unwrap_or((cell, cell));
            codes.extend(a.parse::<i64>().unwrap()..=b.parse::<i64>().unwrap());
        }
        assert_eq!(codes.first(), Some(&0));
        assert_eq!(&codes[1..], &EXIT_CODES[..]);
    }
}
