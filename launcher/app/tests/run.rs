//! The launcher program itself, on made-up folders: each test lays out an installation or a checkout in a folder of
//! its own (build/launcher/tmp), with the launcher and, as mtf-recomp.exe, the test child (tests/child/main.rs), a
//! stand-in for the game that writes down how it was started and does what MTF_TEST_CHILD says. Never the real
//! game. MTF_LAUNCHER_QUIET=1: messages come on standard error and no window is brought to the front.
//! doc: docs/dev/reference/launcher.md#how-it-is-tested
#![cfg(windows)]
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, reason = "a test stops at the first surprise")]

use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::time::{Duration, Instant};

use mtf_launcher_core::install::path_key;
use mtf_launcher_core::report::{EXIT_CPU, EXIT_NO_GAME, EXIT_START_FAILED, code_text};
use mtf_launcher_core::texts::{self, Texts};

const LAUNCHER: &str = env!("CARGO_BIN_EXE_mtf-launcher");
const CHILD: &str = env!("CARGO_BIN_EXE_launcher-test-child");
const START_LINE: &str = "mtf-recomp avx2 build (x86-64-v3; this CPU x86-64-v3), log C:/made-up/logs/boot-1-avx2-1.log";
/// Variables of the developer's shell that would change what the launcher passes.
const CLEARED: [&str; 4] = ["MTF_GPU", "MTF_SAVE_DIR", "MTF_TEST_CPU_LEVEL", "MTF_TEST_CHILD_RESTARTED"];

/// Removes what earlier runs left of this test. Each run has its own process id in the name, and its links kept that
/// run's whole launcher on the disk (39 runs by 2026-12-23). A run of the last ten minutes may still be going.
fn sweep(tmp: &Path, name: &str) {
    for entry in std::fs::read_dir(tmp).into_iter().flatten().flatten() {
        let file_name = entry.file_name();
        let id = file_name.to_str().and_then(|n| n.strip_prefix(name)).and_then(|n| n.strip_prefix('-'));
        let earlier = id.is_some_and(|id| id.parse::<u32>().is_ok());
        let age = entry.metadata().and_then(|m| m.modified()).ok().and_then(|t| t.elapsed().ok());
        if earlier && age.is_some_and(|a| a > Duration::from_secs(600)) {
            let _ = std::fs::remove_dir_all(entry.path());
        }
    }
}

/// A folder of its own for one test, emptied first.
fn folder(name: &str) -> PathBuf {
    sweep(Path::new(env!("CARGO_TARGET_TMPDIR")), name);
    // absolute and without "..": the folder as the programs started in it see it (cargo's path has the "..")
    let dir =
        std::path::absolute(Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("{name}-{}", std::process::id())))
            .unwrap();
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

/// `to` made the same file as `from` (a hard link: nothing large is copied), its folders made.
fn place(from: &str, to: &Path) {
    std::fs::create_dir_all(to.parent().unwrap()).unwrap();
    if std::fs::hard_link(from, to).is_err() {
        std::fs::copy(from, to).unwrap();
    }
}

/// An installation: the launcher, the game beside it and the runtime's installation marker.
fn installation(name: &str) -> PathBuf {
    let dir = unmarked(name);
    std::fs::write(dir.join(mtf_launcher_core::install::INSTALL_MARKER), "made up\n").unwrap();
    dir
}

/// The launcher and the game beside it without the marker (a folder made before installations had one).
fn unmarked(name: &str) -> PathBuf {
    let dir = folder(name);
    place(LAUNCHER, &dir.join("MTF Recomp.exe"));
    place(CHILD, &dir.join("mtf-recomp.exe"));
    dir
}

/// A checkout: ARCHITECTURE.md at its root, the launcher in build/, the game built in build/bin/avx2 or not.
fn checkout(name: &str, built: bool) -> PathBuf {
    let dir = folder(name);
    std::fs::write(dir.join("ARCHITECTURE.md"), "made up\n").unwrap();
    place(LAUNCHER, &dir.join("build").join("MTF Recomp.exe"));
    if built {
        place(CHILD, &dir.join("build").join("bin").join("avx2").join("mtf-recomp.exe"));
    }
    dir
}

fn launcher_in(dir: &Path) -> PathBuf {
    let build = dir.join("build").join("MTF Recomp.exe");
    if build.is_file() { build } else { dir.join("MTF Recomp.exe") }
}

fn command(dir: &Path, steps: &str, env: &[(&str, &str)], args: &[&str]) -> Command {
    let mut c = Command::new(launcher_in(dir));
    // no arguments would open the window
    c.args(if args.is_empty() { &["--play"][..] } else { args })
        .env("MTF_LAUNCHER_QUIET", "1")
        .env("MTF_TEST_CHILD", steps)
        .env("MTF_TEST_CHILD_OUT", dir.join("starts.txt"));
    for v in CLEARED {
        c.env_remove(v);
    }
    for (k, v) in env {
        c.env(k, v);
    }
    c.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    c
}

fn launch(dir: &Path, steps: &str, env: &[(&str, &str)], args: &[&str]) -> Output {
    command(dir, steps, env, args).output().unwrap()
}

/// One start of the child, as it wrote it down.
#[derive(Debug)]
struct Start {
    pid: u32,
    program: PathBuf,
    cwd: PathBuf,
    args: Vec<String>,
}

fn starts(dir: &Path) -> Vec<Start> {
    let Ok(text) = std::fs::read_to_string(dir.join("starts.txt")) else {
        return Vec::new();
    };
    text.lines()
        .map(|l| {
            let f: Vec<&str> = l.split('\t').collect();
            let args = if f[3].is_empty() { vec![] } else { f[3].split('\u{1f}').map(String::from).collect() };
            Start { pid: f[0].parse().unwrap(), program: f[1].into(), cwd: f[2].into(), args }
        })
        .collect()
}

fn same(a: &Path, b: &Path) -> bool {
    path_key(a) == path_key(b)
}

/// The launcher's standard error says `key` filled with `values`, in one of its languages (the system's decides).
fn says(stderr: &[u8], key: &str, values: &[(&str, &str)]) -> bool {
    let text = String::from_utf8_lossy(stderr);
    texts::languages().any(|lang| text.contains(&Texts::new(lang).fill(key, values)))
}

fn shown(p: &Path) -> String {
    p.to_string_lossy().replace('/', "\\")
}

#[test]
fn an_installation_starts_its_game_with_the_players_arguments() {
    let dir = installation("installed");
    let args = ["--fullscreen", "1", "a \"b\" c", "x y\\", "é"];
    let out = launch(&dir, "exit:0", &[], &args);
    assert_eq!(out.status.code(), Some(0), "{}", String::from_utf8_lossy(&out.stderr));
    assert!(out.stderr.is_empty(), "a normal end says nothing: {}", String::from_utf8_lossy(&out.stderr));
    let s = starts(&dir);
    assert_eq!(s.len(), 1);
    assert!(same(&s[0].program, &dir.join("mtf-recomp.exe")));
    assert!(same(&s[0].cwd, &dir));
    // the marked game takes Vulkan from its own table (install-folders.md#the-defaults): nothing but the player's
    assert_eq!(s[0].args, args.iter().map(|a| a.to_string()).collect::<Vec<_>>());
}

#[test]
fn a_folder_without_the_marker_starts_its_game_with_vulkan() {
    let dir = unmarked("unmarked");
    let out = launch(&dir, "exit:0", &[], &["--seconds=5"]);
    assert_eq!(out.status.code(), Some(0), "{}", String::from_utf8_lossy(&out.stderr));
    assert_eq!(starts(&dir)[0].args, ["--gpu", "vulkan", "--seconds=5"]);
}

#[test]
fn a_checkout_starts_its_build_on_the_players_save() {
    if mtf_launcher_core::cpu::level() < 3 {
        return; // this PC runs no build of the game: the next tests check what it is told
    }
    let dir = checkout("checkout", true);
    let out = launch(&dir, "exit:0", &[], &[]);
    assert_eq!(out.status.code(), Some(0), "{}", String::from_utf8_lossy(&out.stderr));
    let s = starts(&dir);
    assert!(same(&s[0].program, &dir.join("build/bin/avx2/mtf-recomp.exe")), "{:?}", s[0].program);
    assert!(same(&s[0].cwd, &dir));
    assert_eq!(s[0].args[..3], ["--gpu", "vulkan", "--save-dir"]);
    assert!(same(Path::new(&s[0].args[3]), &dir.join("build/save-dono")));
}

#[test]
fn an_option_in_the_environment_is_left_to_the_game() {
    if mtf_launcher_core::cpu::level() < 3 {
        return;
    }
    let dir = checkout("environment", true);
    launch(&dir, "exit:0", &[("MTF_GPU", "null")], &[]);
    assert_eq!(starts(&dir)[0].args[0], "--save-dir");
}

#[test]
fn no_game_says_where_it_looked() {
    let dir = folder("no-game");
    place(LAUNCHER, &dir.join("MTF Recomp.exe"));
    let out = launch(&dir, "exit:0", &[], &[]);
    assert_eq!(out.status.code(), Some(EXIT_NO_GAME));
    assert!(says(&out.stderr, texts::NO_GAME_INSTALLED, &[("path", &shown(&dir.join("mtf-recomp.exe")))]));
    let dir = checkout("no-build", false);
    let out = launch(&dir, "exit:0", &[], &[]);
    assert_eq!(out.status.code(), Some(EXIT_NO_GAME));
    let paths = shown(&dir.join("build/bin/avx2/mtf-recomp.exe"));
    assert!(says(&out.stderr, texts::NO_GAME_DEV, &[("paths", &paths)]), "{}", String::from_utf8_lossy(&out.stderr));
}

#[test]
fn a_processor_below_x86_64_v3_is_told_and_nothing_starts() {
    let dir = checkout("cpu", true);
    for level in ["2", "1"] {
        let out = launch(&dir, "exit:0", &[("MTF_TEST_CPU_LEVEL", level)], &[]);
        assert_eq!(out.status.code(), Some(EXIT_CPU));
        assert!(says(&out.stderr, texts::CPU_TOO_OLD, &[]), "{}", String::from_utf8_lossy(&out.stderr));
    }
    assert!(starts(&dir).is_empty());
    let dir = installation("cpu-installed");
    let out = launch(&dir, "exit:0", &[("MTF_TEST_CPU_LEVEL", "2")], &[]);
    assert_eq!(out.status.code(), Some(EXIT_CPU));
    assert!(starts(&dir).is_empty());
}

#[test]
fn missing_game_data_is_told_with_the_log() {
    let dir = installation("no-data");
    let steps =
        format!("say:{START_LINE}|say:kernel: process exit 2: the game's main.npdm cannot be read (run x)|exit:2");
    let out = launch(&dir, &steps, &[], &[]);
    assert_eq!(out.status.code(), Some(2));
    assert!(says(&out.stderr, texts::CAUSE_NOT_PREPARED_INSTALLED, &[]));
    assert!(says(&out.stderr, texts::CODE, &[("code", "2")]));
    assert!(says(&out.stderr, texts::LOG, &[("path", "C:\\made-up\\logs\\boot-1-avx2-1.log")]));
}

#[test]
fn missing_vulkan_is_told() {
    let dir = installation("no-vulkan");
    let why = "no Vulkan loader on this PC (vulkan-1.dll): install the GPU's driver";
    let out = launch(&dir, &format!("say:{START_LINE}|say:--gpu vulkan: {why}|exit:2"), &[], &[]);
    assert_eq!(out.status.code(), Some(2));
    assert!(says(&out.stderr, texts::CAUSE_VULKAN, &[]));
    assert!(says(&out.stderr, texts::DETAIL, &[("text", why)]));
}

#[test]
fn a_failure_code_is_told_with_its_meaning() {
    let dir = installation("fatal");
    let out = launch(&dir, "say:fatal: nvn: a table is missing|exit:70", &[], &[]);
    assert_eq!(out.status.code(), Some(70));
    assert!(says(&out.stderr, "launcher.exit.70", &[]));
    assert!(says(&out.stderr, texts::DETAIL, &[("text", "nvn: a table is missing")]));
    assert!(says(&out.stderr, texts::LOG_NONE, &[]));
    let out = launch(&dir, "exit:-1073741819", &[], &[]); // 0xC0000005, an access violation
    assert!(says(&out.stderr, texts::EXIT_OTHER, &[]));
    assert!(says(&out.stderr, texts::CODE, &[("code", &code_text(0xC000_0005))]));
}

#[test]
fn a_program_windows_cannot_start_is_told() {
    let dir = folder("not-a-program");
    place(LAUNCHER, &dir.join("MTF Recomp.exe"));
    std::fs::write(dir.join("mtf-recomp.exe"), "not a program\n").unwrap();
    let out = launch(&dir, "exit:0", &[], &[]);
    assert_eq!(out.status.code(), Some(EXIT_START_FAILED));
    let text = String::from_utf8_lossy(&out.stderr);
    let prefix = |lang| Texts::new(lang).fill(texts::START_FAILED, &[("reason", "")]);
    assert!(texts::languages().any(|l| text.contains(&prefix(l))), "{text}");
}

#[test]
fn a_restarted_run_is_followed_to_its_end() {
    let dir = installation("restart");
    let out = command(
        &dir,
        "say:first run|restart|sleep:300|exit:0",
        &[("MTF_TEST_CHILD_AFTER_RESTART", "sleep:700|exit:3")],
        &["--x", "1"],
    )
    .output()
    .unwrap();
    assert_eq!(out.status.code(), Some(3), "{}", String::from_utf8_lossy(&out.stderr));
    let s = starts(&dir);
    assert_eq!(s.len(), 2);
    assert_eq!(s[0].args, s[1].args);
    assert_ne!(s[0].pid, s[1].pid);
    assert!(says(&out.stderr, "launcher.exit.3", &[]));
    assert!(!String::from_utf8_lossy(&out.stderr).contains("first run"), "the first run's words are not the second's");
}

/// Ends the launcher as Task Manager would: the job ends the game with it.
#[test]
fn ending_the_launcher_ends_the_game() {
    let dir = installation("kill");
    let mut launcher = command(&dir, "sleep:60000", &[], &[]).spawn().unwrap();
    let game = wait_for_start(&dir, &mut launcher);
    launcher.kill().unwrap();
    launcher.wait().unwrap();
    assert!(ends_within(game, Duration::from_secs(5)), "the game outlived the launcher");
}

#[test]
fn a_second_launcher_brings_the_game_forward_and_starts_nothing() {
    let dir = installation("second");
    let mut first = command(&dir, "window|sleep:60000", &[], &[]).spawn().unwrap();
    let game = wait_for_start(&dir, &mut first);
    let out = launch(&dir, "exit:0", &[], &[]);
    let _ = first.kill();
    let _ = first.wait();
    assert_eq!(out.status.code(), Some(0));
    let text = String::from_utf8_lossy(&out.stderr);
    assert!(text.contains(&format!("process {game} would come to the front")), "{text}");
    assert_eq!(starts(&dir).len(), 1);
}

#[test]
fn a_game_started_without_the_launcher_is_brought_forward() {
    let dir = installation("started-alone");
    let mut game = Command::new(dir.join("mtf-recomp.exe"))
        .env("MTF_TEST_CHILD", "window|sleep:60000")
        .env("MTF_TEST_CHILD_OUT", dir.join("starts.txt"))
        .stderr(Stdio::null())
        .spawn()
        .unwrap();
    let pid = wait_for_start(&dir, &mut game);
    let out = launch(&dir, "exit:0", &[], &[]);
    let _ = game.kill();
    let _ = game.wait();
    assert_eq!(out.status.code(), Some(0));
    assert!(String::from_utf8_lossy(&out.stderr).contains(&format!("process {pid} would come to the front")));
    assert_eq!(starts(&dir).len(), 1);
}

/// The pid of the first start written down, while `parent` still runs.
fn wait_for_start(dir: &Path, parent: &mut Child) -> u32 {
    let end = Instant::now() + Duration::from_secs(20);
    while Instant::now() < end {
        if let Some(s) = starts(dir).first() {
            return s.pid;
        }
        assert!(parent.try_wait().unwrap().is_none(), "ended before the game started");
        std::thread::sleep(Duration::from_millis(50));
    }
    panic!("the game did not start");
}

fn ends_within(pid: u32, d: Duration) -> bool {
    use windows_sys::Win32::Foundation::{CloseHandle, WAIT_OBJECT_0};
    use windows_sys::Win32::System::Threading::{OpenProcess, PROCESS_SYNCHRONIZE, WaitForSingleObject};
    // SAFETY: a process handle opened, waited on and closed here; a process already gone gives a null handle.
    unsafe {
        let h = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
        if h.is_null() {
            return true;
        }
        let ended = WaitForSingleObject(h, d.as_millis() as u32) == WAIT_OBJECT_0;
        CloseHandle(h);
        ended
    }
}
