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
    FirewallRemove,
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
                Some("--prepare" | "--status" | "--firewall-remove" | "--demo") if mode.is_none() => {
                    mode = Some(match arg.to_str() {
                        Some("--prepare") => Mode::Prepare,
                        Some("--status") => Mode::Status,
                        Some("--firewall-remove") => Mode::FirewallRemove,
                        _ => Mode::Demo(value()?.to_string_lossy().into_owned()),
                    })
                }
                Some("--install") => install = Some(PathBuf::from(value()?)),
                Some("--data") => data = Some(PathBuf::from(value()?)),
                Some("--game") => game = Some(PathBuf::from(value()?)),
                Some(s) if s.starts_with("--game=") => {
                    let path = s.strip_prefix("--game=").filter(|p| !p.is_empty()).ok_or_else(bad)?;
                    game = Some(PathBuf::from(path));
                }
                Some("--language") => lang = Some(value()?.to_string_lossy().into_owned()),
                Some("--force" | "--from" | "--cancel-file") => extra.extend([arg.clone(), value()?]),
                Some("--remove-vendor") => extra.push(arg.clone()),
                Some("--vendor" | "--accept-licenses") => {
                    for item in value()?.to_string_lossy().split(',') {
                        if arg == "--vendor" && matches!(item, "fsr" | "dlss" | "xess" | "none") {
                            engines.insert(item.into());
                        } else if arg == "--accept-licenses" && matches!(item, "amd" | "nvidia" | "intel") {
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
        let install = install.unwrap_or_else(|| {
            if matches!(mode, Mode::Window | Mode::FirewallRemove) {
                package::default_folder(root)
            } else {
                root.into()
            }
        });
        let install = std::path::absolute(install)?;
        let game = game.map(std::path::absolute).transpose()?;
        // The launcher owns its data root, which can be outside the portable installation.
        let managed_data = env_data.filter(|v| !v.is_empty()).map(std::path::absolute).transpose()?;
        let data = data.or_else(|| managed_data.clone()).map(std::path::absolute).transpose()?;
        if mode == Mode::Prepare
            && data != managed_data
            && data.as_ref().is_some_and(|p| p != &install && p != &install.join("recompdata"))
        {
            return Err(Failure::new("usage", "--data", 110));
        }
        Ok(Self { mode, install, data, game, lang, extra, engines, licenses })
    }
    /// The user may change the destination after parsing. Repair, Play and --status must follow the
    /// completed copy there, just like folders_decide when the player opens the program directly.
    pub fn data(&self) -> PathBuf {
        if let Some(path) = &self.data {
            return path.clone();
        }
        mtf_launcher_core::folders::prepared_data(&self.install, |p| p.is_file()).unwrap_or_else(|| {
            if self.mode == Mode::Prepare { self.install.join("recompdata") } else { self.install.clone() }
        })
    }
    pub fn args(&self) -> Vec<OsString> {
        let mut args =
            vec!["--install".into(), self.install.as_os_str().into(), "--data".into(), self.data().as_os_str().into()];
        if let Some(p) = &self.game {
            args.extend(["--game".into(), p.as_os_str().into()]);
        }
        args.extend(self.extra.clone());
        for (engine, vendor) in [("fsr", "amd"), ("dlss", "nvidia"), ("xess", "intel")] {
            if self.engines.contains(engine) && self.licenses.contains(vendor) {
                args.extend(["--vendor".into(), engine.into(), "--accept-licenses".into(), vendor.into()]);
            }
        }
        args
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_firewall_rule_is_taken_away_from_the_folder_the_window_installs_to() {
        let parse = |args: &[&str]| Options::parse(args.iter().map(OsString::from), Path::new("setup"), None).unwrap();
        let remove = parse(&["--firewall-remove"]);
        assert_eq!((remove.mode, remove.install), (Mode::FirewallRemove, parse(&[]).install));
    }
    #[test]
    fn only_requested_engines_with_their_own_accepted_license_reach_the_runner() {
        for (engine, vendor) in [("dlss", "nvidia"), ("fsr", "amd"), ("xess", "intel")] {
            let requested = ["--vendor", "dlss,fsr,xess", "--accept-licenses", vendor];
            let opts = Options::parse(requested.map(OsString::from), Path::new("setup"), None).unwrap();
            let args = opts.args();
            assert_eq!(&args[4..], ["--vendor", engine, "--accept-licenses", vendor].map(OsString::from));
        }
        let missing = ["--vendor", "xess", "--accept-licenses", "nvidia,amd"];
        let opts = Options::parse(missing.map(OsString::from), Path::new("setup"), None).unwrap();
        assert_eq!(opts.args().len(), 4);
    }
}
