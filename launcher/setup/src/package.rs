//! Package-relative tools and explicit checkout overrides.
//! doc: docs/dev/reference/setup-program.md#package-layout

use std::{
    env,
    ffi::OsString,
    path::{Path, PathBuf},
    process::{Command, Stdio},
};

#[derive(Clone)]
pub struct Package {
    pub root: PathBuf,
    pub python: PathBuf,
    pub runner: PathBuf,
}

impl Package {
    pub fn locate(root: &Path, var: impl Fn(&str) -> Option<OsString>) -> Result<Self, (&'static str, PathBuf)> {
        let python = Self::interpreter(root, &var)?;
        let runner = var("MTF_SETUP_RUNNER").map(PathBuf::from).unwrap_or_else(|| root.join("tools/setup/run.py"));
        if !runner.is_file() {
            return Err(("runner", runner));
        }
        Ok(Self { root: root.into(), python, runner })
    }
    pub fn interpreter(
        root: &Path,
        var: impl Fn(&str) -> Option<OsString>,
    ) -> Result<PathBuf, (&'static str, PathBuf)> {
        let python = var("MTF_SETUP_PYTHON").map(PathBuf::from).unwrap_or_else(|| {
            root.join(if cfg!(windows) { "tools/python/python.exe" } else { "tools/python/bin/python3" })
        });
        if !python.is_file() {
            return Err(("python", python));
        }
        Ok(python)
    }
    pub fn command(&self) -> Command {
        #[cfg(unix)]
        let mut cmd = {
            let mut cmd = Command::new("setpriv");
            cmd.args(["--pdeathsig", "TERM", "--", "setsid"]).arg(&self.python);
            cmd
        };
        #[cfg(windows)]
        let mut cmd = Command::new(&self.python);
        cmd.args(["-B", "-X", "utf8", "-u"]).arg(&self.runner).stdin(Stdio::null()).env("PYTHONDONTWRITEBYTECODE", "1");
        // the package's own Python: nothing of another one installed on the PC reaches it or the steps it starts
        cmd.env("PYTHONNOUSERSITE", "1").env_remove("PYTHONHOME").env_remove("PYTHONPATH");
        for (var, rel) in [
            ("MTF_CLANG", if cfg!(windows) { "tools/llvm/bin/clang.exe" } else { "tools/llvm/bin/clang" }),
            ("MTF_VULKAN_SDK", "tools/vulkan"),
        ] {
            let path = self.root.join(rel);
            if env::var_os(var).is_none() && path.exists() {
                cmd.env(var, path);
            }
        }
        cmd
    }
}

pub fn default_folder(root: &Path) -> PathBuf {
    if cfg!(windows) {
        env::var_os("LOCALAPPDATA").map(PathBuf::from).map(|p| p.join("Programs"))
    } else {
        env::var_os("XDG_DATA_HOME")
            .map(PathBuf::from)
            .or_else(|| env::var_os("HOME").map(|p| PathBuf::from(p).join(".local/share")))
    }
    .map(|p| p.join("MTF Recomp"))
    .unwrap_or_else(|| root.into())
}
