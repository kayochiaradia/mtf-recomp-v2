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
        for name in [payload::LAUNCHER, "pipeline-states.txt", "SDL3.dll"] {
            fs::write(p.join(name), name).unwrap();
        }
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
    let before = fs::metadata(dest.join(payload::LAUNCHER)).unwrap().modified().unwrap();
    let output = invoke().args(["--game", "missing.nup"]).output().unwrap();
    assert_eq!(output.status.code(), Some(122));
    assert_eq!(String::from_utf8(output.stdout).unwrap().trim_end(), "wrong-input game refused");
    assert_eq!(before, fs::metadata(dest.join(payload::LAUNCHER)).unwrap().modified().unwrap());
    let _held = payload::claim(&dest).unwrap();
    assert_eq!(invoke().output().unwrap().status.code(), Some(123));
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
