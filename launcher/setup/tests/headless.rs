//! Exercise the shipped CLI with a stand-in Python runner. All writes stay in a disposable package.
#![cfg(test)]
use mtf_launcher_core::install::INSTALL_MARKER;
use mtf_setup::payload;
use std::{
    fs,
    path::PathBuf,
    process::Command,
    sync::atomic::{AtomicUsize, Ordering},
};

static NUMBER: AtomicUsize = AtomicUsize::new(0);
struct Package(PathBuf);
impl Package {
    fn new() -> Self {
        let p = std::env::temp_dir().join(format!(
            "mtf-cli-{}-{}",
            std::process::id(),
            NUMBER.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir_all(p.join("tools/setup")).unwrap();
        fs::create_dir(p.join("kit")).unwrap();
        fs::create_dir(p.join("fonts")).unwrap();
        fs::create_dir(p.join("brand")).unwrap();
        fs::create_dir(p.join("files")).unwrap();
        fs::write(p.join("files").join(payload::LAUNCHER), "launcher").unwrap();
        for name in ["pipeline-states.txt", "SDL3.dll"] {
            fs::write(p.join(name), name).unwrap();
        }
        fs::create_dir_all(p.join("licences/sdl3")).unwrap();
        fs::write(p.join("licences/sdl3/LICENSE.txt"), "the text").unwrap();
        fs::copy(env!("CARGO_BIN_EXE_mtf-setup"), p.join("setup-bin")).unwrap();
        if cfg!(windows) {
            fs::rename(p.join("setup-bin"), p.join("setup-bin.exe")).unwrap();
        }
        fs::write(
            p.join("tools/setup/run.py"),
            r#"
import sys, json
from pathlib import Path
args = sys.argv[1:]
data = Path(args[args.index('--data')+1])
data.mkdir(exist_ok=True, parents=True)
(data/'args.json').write_text(json.dumps(args))
if '--status' in args:
    code = 120 if (data/'stale').exists() else 0
    print(json.dumps(dict(v=1,type='done',result='needed' if code else 'current',exit=code)))
    sys.exit(code)
if '--game' in args:
    print('wrong-input game refused')
    sys.exit(122)
print('progress 1 Already built')
"#,
        )
        .unwrap();
        Self(p)
    }
    fn cmd(&self) -> Command {
        let exe = self.0.join(if cfg!(windows) { "setup-bin.exe" } else { "setup-bin" });
        let mut cmd = Command::new(exe);
        let python = std::env::var_os("MTF_SETUP_TEST_PYTHON").map(PathBuf::from).unwrap_or_else(|| {
            let name = if cfg!(windows) { "python.exe" } else { "python3" };
            std::env::split_paths(&std::env::var_os("PATH").unwrap())
                .map(|p| p.join(name))
                .find(|p| p.is_file())
                .unwrap()
        });
        cmd.env("MTF_SETUP_PYTHON", python).env_remove("MTF_SETUP_RUNNER").env_remove("RECOMPLAUNCHER_DATA");
        cmd
    }
}
impl Drop for Package {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}
#[test]
fn prepare_passes_protocol_and_only_selected_licenses() {
    let p = Package::new();
    let dest = p.0.join("dest");
    let invoke = || {
        let mut cmd = p.cmd();
        cmd.arg("--prepare").arg("--install").arg(&dest).args(["--vendor", "dlss,fsr", "--accept-licenses", "amd"]);
        cmd
    };
    let output = invoke().output().unwrap();
    assert_eq!(output.status.code(), Some(0), "{:?}", output.stderr);
    assert_eq!(String::from_utf8(output.stdout).unwrap().trim_end(), "progress 1 Already built");
    let args: Vec<String> = serde_json::from_slice(&fs::read(dest.join("recompdata/args.json")).unwrap()).unwrap();
    assert!(args.contains(&"fsr".into()) && args.contains(&"amd".into()));
    assert!(!args.contains(&"dlss".into()));
    assert!(dest.join(INSTALL_MARKER).is_file() && dest.join(payload::LAUNCHER).is_file());
    assert!(dest.join("licences/sdl3/LICENSE.txt").is_file());
    let before = fs::metadata(dest.join(payload::LAUNCHER)).unwrap().modified().unwrap();
    let output = invoke().args(["--game", "missing.nup"]).output().unwrap();
    assert_eq!(output.status.code(), Some(122));
    assert_eq!(String::from_utf8(output.stdout).unwrap().trim_end(), "wrong-input game refused");
    assert_eq!(before, fs::metadata(dest.join(payload::LAUNCHER)).unwrap().modified().unwrap());
    let held = payload::claim(&dest).unwrap();
    assert_eq!(invoke().output().unwrap().status.code(), Some(123));
    drop(held);
    assert!(dest.join(".mtf-setup.lock").is_file(), "an installation keeps its lock");
}

/// A folder that was only looked at is left as it was: ours goes, the player's stays.
#[test]
fn a_destination_let_go_of_keeps_nothing_of_setup() {
    let p = Package::new();
    let tried = p.0.join("a/b");
    let claim = payload::claim(&tried).unwrap();
    assert_eq!(payload::claim(&tried).unwrap_err().exit, 123);
    drop(claim);
    assert!(!p.0.join("a").exists());
    fs::create_dir(p.0.join("a")).unwrap();
    drop(payload::claim(&tried).unwrap());
    assert_eq!(fs::read_dir(p.0.join("a")).unwrap().count(), 0, "the player's own folder stays");
    let claim = payload::claim(&tried).unwrap();
    fs::write(tried.join("mine.txt"), "x").unwrap();
    drop(claim);
    assert_eq!(fs::read_dir(&tried).unwrap().count(), 1);
}
#[cfg(unix)]
#[test]
fn prepare_restores_the_launchers_execute_bit() {
    use std::os::unix::fs::PermissionsExt;
    let p = Package::new();
    let dest = p.0.join("dest");
    let launcher = dest.join(payload::LAUNCHER);
    fs::set_permissions(p.0.join("files").join(payload::LAUNCHER), fs::Permissions::from_mode(0o755)).unwrap();
    let run = || p.cmd().args(["--prepare", "--install"]).arg(&dest).output().unwrap();
    assert!(run().status.success());
    fs::set_permissions(&launcher, fs::Permissions::from_mode(0o644)).unwrap();
    assert!(run().status.success());
    assert_ne!(fs::metadata(launcher).unwrap().permissions().mode() & 0o100, 0);
}

/// The launcher shows up only where the game is installed, and the setup program is not copied there.
#[test]
fn an_installation_has_the_launcher_and_no_setup_program() {
    let p = Package::new();
    let dest = p.0.join("dest");
    assert!(p.cmd().args(["--prepare", "--install"]).arg(&dest).output().unwrap().status.success());
    let mut names: Vec<_> =
        fs::read_dir(&dest).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
    names.sort();
    let mut expected = [
        ".mtf-setup.lock",
        payload::LAUNCHER,
        "SDL3.dll",
        "brand",
        "fonts",
        "kit",
        "licences",
        INSTALL_MARKER,
        "pipeline-states.txt",
        "recompdata",
    ];
    expected.sort_unstable();
    if cfg!(windows) {
        assert_eq!(names, expected);
    }
    assert!(!p.0.join(payload::LAUNCHER).exists());
    // a RecompLauncher prepares the game in the package's own folder and starts the launcher at its top
    assert!(p.cmd().arg("--prepare").output().unwrap().status.success());
    assert_eq!(fs::read_to_string(p.0.join(payload::LAUNCHER)).unwrap(), "launcher");
}

#[test]
fn status_checks_the_marker_then_the_plan() {
    let p = Package::new();
    let invoke = || {
        let output = p.cmd().arg("--status").output().unwrap();
        (
            output.status.code().unwrap(),
            serde_json::from_slice::<serde_json::Value>(&output.stdout).unwrap()["status"].as_str().unwrap().to_owned(),
        )
    };
    assert_eq!(invoke(), (113, "not-prepared".into()));
    fs::create_dir(p.0.join("game")).unwrap();
    fs::write(p.0.join("game/ready.json"), "{}").unwrap();
    assert_eq!(invoke(), (0, "prepared".into()));
    fs::write(p.0.join("stale"), "").unwrap();
    assert_eq!(invoke(), (114, "needs-update".into()));
    fs::create_dir(p.0.join("recompdata")).unwrap();
    fs::rename(p.0.join("game"), p.0.join("recompdata/game")).unwrap();
    assert_eq!(invoke(), (0, "prepared".into()));
}
#[test]
fn repair_keeps_the_existing_portable_game_beside_the_program() {
    let p = Package::new();
    let dest = p.0.join("portable");
    fs::create_dir_all(dest.join("game")).unwrap();
    // An installation made by this program always carries its marker; a folder without it is refused (111).
    fs::write(dest.join(INSTALL_MARKER), "").unwrap();
    fs::write(dest.join("game/ready.json"), "{}").unwrap();
    let result = p.cmd().arg("--prepare").arg("--install").arg(&dest).output().unwrap();
    assert!(result.status.success());
    assert!(dest.join("args.json").is_file());
    assert!(!dest.join("recompdata/args.json").is_file());
}
#[test]
fn a_failed_repair_is_tried_again_in_the_same_data_folder() {
    let p = Package::new();
    for nested in ["one/recompdata", "two"] {
        let dest = p.0.join(&nested[..3]);
        fs::create_dir_all(p.0.join(nested).join("game")).unwrap();
        fs::write(dest.join(INSTALL_MARKER), "").unwrap();
        // what a repair that stopped leaves: no ready.json, the state of its steps
        fs::write(p.0.join(nested).join("game/setup-state.json"), "{}").unwrap();
        assert!(p.cmd().arg("--prepare").arg("--install").arg(&dest).output().unwrap().status.success());
        assert!(p.0.join(nested).join("args.json").is_file());
    }
}
#[test]
fn a_folder_that_is_no_installation_is_refused_untouched() {
    let p = Package::new();
    // a stranger's folder: one file of someone else's and no marker
    let dest = p.0.join("stranger");
    fs::create_dir(&dest).unwrap();
    fs::write(dest.join("notes.txt"), "mine").unwrap();
    // a folder inside the payload's own (the copy would copy the payload into itself)
    let inside = p.0.join("kit/x");
    fs::create_dir(&inside).unwrap();
    for into in [&dest, &inside] {
        let result = p.cmd().arg("--prepare").arg("--install").arg(into).output().unwrap();
        assert_eq!(result.status.code(), Some(111), "{}", into.display());
        assert!(!String::from_utf8_lossy(&result.stderr).trim().is_empty());
        assert!(!into.join(INSTALL_MARKER).exists(), "{}", into.display());
        assert!(!into.join(payload::LAUNCHER).exists(), "{}", into.display());
    }
    assert_eq!(fs::read_to_string(dest.join("notes.txt")).unwrap(), "mine");
    // an empty folder is accepted (the lock this program leaves is all it holds when the copy starts)
    let empty = p.0.join("empty");
    fs::create_dir(&empty).unwrap();
    let result = p.cmd().arg("--prepare").arg("--install").arg(&empty).output().unwrap();
    assert!(result.status.success());
    assert!(empty.join(INSTALL_MARKER).is_file() && empty.join(payload::LAUNCHER).is_file());
}
#[test]
fn managed_prepare_forwards_a_single_game_argument_and_external_data() {
    let p = Package::new();
    let external = Package::new();
    let data = external.0.join("managed data");
    let game = p.0.join("cópia = 1.nup");
    let output = p
        .cmd()
        .env("RECOMPLAUNCHER_DATA", &data)
        .arg("--prepare")
        .arg(format!("--game={}", game.display()))
        .output()
        .unwrap();
    assert_eq!(output.status.code(), Some(122));
    assert!(String::from_utf8(output.stdout).unwrap().contains("wrong-input game refused"));
    let args: Vec<String> = serde_json::from_slice(&fs::read(data.join("args.json")).unwrap()).unwrap();
    assert!(args.windows(2).any(|a| a[0] == "--game" && a[1] == game.to_string_lossy()));
    assert_eq!(p.cmd().args(["--prepare", "--game="]).output().unwrap().status.code(), Some(110));
}

#[test]
fn missing_tools_and_invalid_paths_have_actions() {
    let p = Package::new();
    let output = p.cmd().env("MTF_SETUP_PYTHON", p.0.join("missing")).arg("--prepare").output().unwrap();
    assert_eq!(output.status.code(), Some(111));
    assert!(String::from_utf8(output.stderr).unwrap().contains("MTF_SETUP_PYTHON"));
    assert_eq!(p.cmd().args(["--prepare", "--data", "elsewhere"]).output().unwrap().status.code(), Some(110));
    fs::remove_file(p.0.join("tools/setup/run.py")).unwrap();
    let output = p.cmd().arg("--prepare").output().unwrap();
    assert!(String::from_utf8(output.stderr).unwrap().contains("MTF_SETUP_RUNNER"));
}
