//! The public setup command line. The runner receives only options appropriate to the chosen mode.
//! doc: docs/dev/reference/setup-program.md#options

use crate::{engine::Failure, package};
use std::{
    collections::BTreeSet,
    ffi::OsString,
    path::{Path, PathBuf},
};

#[derive(Clone, PartialEq, Debug)]
pub enum Mode {
    Window,
    Prepare,
    Status,
    Demo(String),
}

#[derive(Clone)]
pub struct Options {
    pub mode: Mode,
    pub install: PathBuf,
    pub data: Option<PathBuf>,
    pub game: Option<PathBuf>,
    pub lang: Option<String>,
    pub extra: Vec<OsString>,
    pub engines: BTreeSet<String>,
    pub licenses: BTreeSet<String>,
}

impl Options {
    pub fn parse(
        args: impl IntoIterator<Item = OsString>,
        root: &Path,
        env_data: Option<OsString>,
    ) -> Result<Self, Failure> {
        let mut mode = None;
        let mut install = None;
        let mut data = None;
        let mut game = None;
        let mut lang = None;
        let mut extra = vec![];
        let mut engines = BTreeSet::new();
        let mut licenses = BTreeSet::new();
        let mut args = args.into_iter();
        while let Some(arg) = args.next() {
            let bad = || Failure::new("usage", arg.to_string_lossy(), 110);
            let mut value =
                || args.next().filter(|v| !v.is_empty() && !v.to_string_lossy().starts_with("--")).ok_or_else(bad);
            match arg.to_str() {
                Some("--prepare" | "--status" | "--demo") if mode.is_none() => {
                    mode = Some(match arg.to_str() {
                        Some("--prepare") => Mode::Prepare,
                        Some("--status") => Mode::Status,
                        _ => Mode::Demo(value()?.to_string_lossy().into_owned()),
                    })
                }
                Some("--install") => install = Some(PathBuf::from(value()?)),
                Some("--data") => data = Some(PathBuf::from(value()?)),
                Some("--game") => game = Some(PathBuf::from(value()?)),
                Some("--language") => lang = Some(value()?.to_string_lossy().into_owned()),
                Some("--force" | "--from" | "--cancel-file") => extra.extend([arg.clone(), value()?]),
                Some("--remove-vendor") => extra.push(arg.clone()),
                Some("--vendor" | "--accept-licenses") => {
                    for item in value()?.to_string_lossy().split(',') {
                        if arg == "--vendor" && matches!(item, "fsr" | "dlss" | "none") {
                            engines.insert(item.into());
                        } else if arg == "--accept-licenses" && matches!(item, "amd" | "nvidia") {
                            licenses.insert(item.into());
                        } else {
                            return Err(bad());
                        }
                    }
                }
                _ => return Err(bad()),
            }
        }
        let mode = mode.unwrap_or(Mode::Window);
        if engines.contains("none") && engines.len() > 1
            || extra.iter().any(|x| x == "--remove-vendor") && engines.iter().any(|x| x != "none")
        {
            return Err(Failure::new("usage", "--vendor", 110));
        }
        engines.remove("none");
        let install =
            install.unwrap_or_else(|| if mode == Mode::Window { package::default_folder(root) } else { root.into() });
        let install = std::path::absolute(install)?;
        let game = game.map(std::path::absolute).transpose()?;
        let data = data
            .or_else(|| env_data.filter(|v| !v.is_empty()).map(PathBuf::from))
            .or_else(|| {
                let managed = install.join("recompdata");
                let managed_status = mode == Mode::Status
                    && !install.join("game/ready.json").is_file()
                    && managed.join("game/ready.json").is_file();
                (mode == Mode::Prepare || managed_status).then_some(managed)
            })
            .map(std::path::absolute)
            .transpose()?;
        if mode == Mode::Prepare && data.as_ref().is_some_and(|p| p != &install && p != &install.join("recompdata")) {
            return Err(Failure::new("usage", "--data", 110));
        }
        Ok(Self { mode, install, data, game, lang, extra, engines, licenses })
    }
    pub fn data(&self) -> &Path {
        self.data.as_deref().unwrap_or(&self.install)
    }
    pub fn args(&self) -> Vec<OsString> {
        let mut args =
            vec!["--install".into(), self.install.as_os_str().into(), "--data".into(), self.data().as_os_str().into()];
        if let Some(p) = &self.game {
            args.extend(["--game".into(), p.as_os_str().into()]);
        }
        args.extend(self.extra.clone());
        for (engine, vendor) in [("fsr", "amd"), ("dlss", "nvidia")] {
            if self.engines.contains(engine) && self.licenses.contains(vendor) {
                args.extend(["--vendor".into(), engine.into(), "--accept-licenses".into(), vendor.into()]);
            }
        }
        args
    }
}
