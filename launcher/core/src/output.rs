//! What the game says on its standard error, read for the few facts the launcher tells the player: where the run's
//! log is, and why the run ended. The lines are the runtime's own (`rt_say`, flushed per line; `fatal:`; the CPU
//! check's refusal); a test below finds each one in the runtime's sources, so a changed wording fails there.
//! doc: docs/dev/reference/launcher.md#what-the-game-reports

use std::collections::VecDeque;
use std::io::{BufRead, BufReader, Read};

/// The start line, `mtf-recomp <build> build (x86-64-vN; this CPU x86-64-vN), log <path>` (`runtime/app/main.c`).
const START: &str = "mtf-recomp ";
const START_MID: &str = " build (x86-64-v";
const START_LOG: &str = "), log ";
/// The kernel's end of the run, `kernel: process exit <code>: <why>` (`runtime/core/kernel/kern_thread.c`).
const EXIT: &str = "kernel: process exit ";
/// A fatal error, `fatal: <message>` (`runtime/app/main.c` `on_fatal`, `runtime/cpu/dispatch.c` `rt_fatal`).
const FATAL: &str = "fatal: ";
/// The Vulkan back end could not start, `--gpu vulkan: <why>` (`runtime/app/main.c` `make_vulkan`).
const VULKAN: &str = "--gpu vulkan: ";
/// The game's data is not there (`runtime/core/boot/boot.c`, exit 2).
const NO_DATA: &str = "the game's main.npdm cannot be read";

/// How many of the last lines are kept: the run can write for hours, the launcher keeps only the end.
const KEPT: usize = 4;
/// The longest line kept, in bytes (a line is cut at a character boundary).
const LINE_MAX: usize = 600;

/// The facts the game reported.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Report {
    /// The run's log, from the start line.
    pub log: Option<String>,
    /// The kernel's exit line: its code and why.
    pub exit: Option<(i64, String)>,
    pub fatal: Option<String>,
    /// Why the Vulkan back end did not start.
    pub vulkan: Option<String>,
    /// The game's data is missing (the NPDM could not be read).
    pub no_data: bool,
    /// The last lines, oldest first.
    pub last: VecDeque<String>,
}

impl Report {
    /// Takes one line (without its end of line).
    pub fn line(&mut self, line: &str) {
        let line = cut(line.trim_end_matches(['\r', '\n']));
        if line.trim().is_empty() {
            return;
        }
        if let Some(rest) = line.strip_prefix(START)
            && rest.contains(START_MID)
            && let Some(at) = rest.find(START_LOG)
        {
            self.log = Some(rest[at + START_LOG.len()..].to_string());
        } else if let Some(rest) = line.strip_prefix(EXIT)
            && let Some((code, why)) = rest.split_once(": ")
            && let Ok(code) = code.parse::<i64>()
        {
            self.no_data |= why.starts_with(NO_DATA);
            self.exit = Some((code, why.to_string()));
        } else if let Some(msg) = line.strip_prefix(FATAL) {
            self.fatal.get_or_insert_with(|| msg.to_string());
        } else if let Some(why) = line.strip_prefix(VULKAN) {
            self.vulkan.get_or_insert_with(|| why.to_string());
        }
        if self.last.len() == KEPT {
            self.last.pop_front();
        }
        self.last.push_back(line.to_string());
    }

    /// The line that says best why a run that failed ended: a fatal error, the Vulkan failure, the kernel's reason
    /// (when it is not only the generic one of a fatal error), else the last line the game wrote that is not its
    /// start line.
    pub fn detail(&self) -> Option<&str> {
        if let Some(f) = &self.fatal {
            return Some(f);
        }
        if let Some(v) = &self.vulkan {
            return Some(v);
        }
        if let Some((_, why)) = &self.exit {
            return Some(why);
        }
        self.last.iter().rev().find(|l| !is_start(l)).map(String::as_str)
    }
}

fn is_start(line: &str) -> bool {
    line.strip_prefix(START).is_some_and(|r| r.contains(START_MID) && r.contains(START_LOG))
}

/// A line no longer than [`LINE_MAX`], cut at a character boundary.
fn cut(line: &str) -> &str {
    if line.len() <= LINE_MAX {
        return line;
    }
    let mut end = LINE_MAX;
    while !line.is_char_boundary(end) {
        end -= 1;
    }
    &line[..end]
}

/// Reads a stream of the game's lines to its end (the game's standard error: it ends when every process that holds
/// it has ended). Bytes that are not UTF-8 are replaced, never refused.
pub fn read_report(stream: impl Read) -> Report {
    let mut report = Report::default();
    let mut reader = BufReader::new(stream);
    let mut buf = Vec::new();
    loop {
        buf.clear();
        match reader.read_until(b'\n', &mut buf) {
            Ok(0) | Err(_) => break,
            Ok(_) => report.line(&String::from_utf8_lossy(&buf)),
        }
    }
    report
}

#[cfg(test)]
mod tests {
    use super::*;

    const START_LINE: &str = "mtf-recomp avx2 build (x86-64-v3; this CPU x86-64-v3), log C:/mtf/build/logs/boot-20261209-101500-avx2-4242.log";

    #[test]
    fn the_start_line_gives_the_log() {
        let r = read_report(format!("cfg: a warning\r\n{START_LINE}\r\nboot: game 1.1.1 from x\n").as_bytes());
        assert_eq!(r.log.as_deref(), Some("C:/mtf/build/logs/boot-20261209-101500-avx2-4242.log"));
        assert_eq!(r.detail(), Some("boot: game 1.1.1 from x"));
    }

    #[test]
    fn a_missing_game_copy_is_named() {
        let r = read_report(
            format!(
                "{START_LINE}\nkernel: process exit 2: the game's main.npdm cannot be read (run tools/prepare/extract.py)\n"
            )
            .as_bytes(),
        );
        assert!(r.no_data);
        assert_eq!(r.exit.as_ref().map(|e| e.0), Some(2));
        assert_eq!(r.detail(), Some("the game's main.npdm cannot be read (run tools/prepare/extract.py)"));
    }

    #[test]
    fn a_vulkan_failure_is_named() {
        let r = read_report(
            format!(
                "{START_LINE}\n--gpu vulkan: no Vulkan loader on this PC (vulkan-1.dll): install the GPU's driver\n"
            )
            .as_bytes(),
        );
        assert_eq!(r.vulkan.as_deref(), Some("no Vulkan loader on this PC (vulkan-1.dll): install the GPU's driver"));
        assert_eq!(r.detail(), r.vulkan.as_deref());
        assert!(!r.no_data && r.exit.is_none());
    }

    #[test]
    fn a_fatal_error_comes_before_the_kernels_generic_reason() {
        let text = format!("{START_LINE}\nfatal: nvn: x is missing\nkernel: process exit 70: fatal runtime error\n");
        let r = read_report(text.as_bytes());
        assert_eq!(r.detail(), Some("nvn: x is missing"));
        assert_eq!(r.exit, Some((70, "fatal runtime error".to_string())));
    }

    #[test]
    fn without_a_known_line_the_last_line_is_the_detail() {
        let r = read_report(
            "mtf-recomp: this processor cannot run mtf-recomp, which is built for x86-64-v3 processors only.\n\
             This processor lacks AVX2, FMA.\n"
                .as_bytes(),
        );
        assert_eq!(r.log, None);
        assert_eq!(r.detail(), Some("This processor lacks AVX2, FMA."));
        assert_eq!(read_report(format!("{START_LINE}\n").as_bytes()).detail(), None);
        assert_eq!(read_report(&b""[..]), Report::default());
    }

    #[test]
    fn only_the_last_lines_are_kept_and_long_lines_are_cut() {
        let text: String = (0..1000).map(|i| format!("line {i}\n")).collect();
        let r = read_report(text.as_bytes());
        assert_eq!(r.last, ["line 996", "line 997", "line 998", "line 999"]);
        let long = format!("{}\n", "é".repeat(LINE_MAX));
        let r = read_report(long.as_bytes());
        let kept = r.last.back().unwrap();
        assert!(kept.len() <= LINE_MAX && kept.chars().all(|c| c == 'é'));
    }

    #[test]
    fn bytes_that_are_not_utf8_are_replaced() {
        let r = read_report(&b"kernel: process exit 81: a read \xff failed\n"[..]);
        assert_eq!(r.exit, Some((81, "a read \u{fffd} failed".to_string())));
    }

    /// Each line the launcher reads is one the runtime writes: its format is in the named source.
    #[test]
    fn the_lines_are_the_runtimes() {
        let wrote = [
            ("runtime/app/main.c", "rt_say(\"mtf-recomp %s build (x86-64-v%d; this CPU x86-64-v%d), log %s\""),
            ("runtime/core/kernel/kern_thread.c", "rt_say(\"kernel: process exit %d: %s\""),
            ("runtime/app/main.c", "rt_say(\"fatal: %s\""),
            ("runtime/cpu/dispatch.c", "fprintf(stderr, \"fatal: %s\\n\""),
            ("runtime/app/main.c", "rt_say(\"--gpu vulkan: %s\""),
            ("runtime/core/boot/boot.c", "kern_exit_process(2, \"the game's main.npdm cannot be read"),
        ];
        for (file, text) in wrote {
            let source = std::fs::read_to_string(crate::repo_file(file)).unwrap();
            assert!(source.contains(text), "{file} no longer writes {text}");
        }
        // and they say what the constants above expect
        assert!(wrote[0].1.contains(&format!("{START}%s{START_MID}")) && wrote[0].1.contains(START_LOG));
        assert!(wrote[1].1.contains(EXIT) && wrote[2].1.contains(FATAL) && wrote[4].1.contains(VULKAN));
        assert!(wrote[5].1.contains(NO_DATA));
    }
}
