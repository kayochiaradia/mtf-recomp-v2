//! Where the game keeps what the player looks for: its settings, saves and logs. The rules are the runtime's own
//! (`folders_decide`, `cfg_settings_path`), so the window shows and changes the files the next start reads.
//! doc: docs/dev/reference/install-folders.md

use std::ffi::OsString;
use std::path::{Path, PathBuf};

use crate::install::{Installation, Layout};

pub const LAUNCHER_DATA_ENV: &str = "RECOMPLAUNCHER_DATA";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Folders {
    pub config: PathBuf,
    pub saves: PathBuf,
    /// Where the game keeps the saves' last states (`docs/dev/reference/saves.md#backups`).
    pub backups: PathBuf,
    pub logs: PathBuf,
    /// The player's mods, a folder each (`docs/dev/reference/mods.md`).
    pub mods: PathBuf,
}

/// The folder an installation was prepared in: a finished preparation first, then one that was started (a repair
/// removes ready.json before it rewrites the game). The runtime's rule (runtime/core/base/folders.c).
// doc: docs/dev/reference/install-folders.md#which-data-folder
pub fn prepared_data(install: &Path, is_file: impl Fn(&Path) -> bool) -> Option<PathBuf> {
    ["ready.json", "setup-state.json"]
        .iter()
        .flat_map(|made| [install.to_path_buf(), install.join("recompdata")].map(|d| (d, made)))
        .find(|(d, made)| is_file(&d.join("game").join(made)))
        .map(|(d, _)| d)
}

/// `env` gives a variable that is set and not empty; `is_file` answers whether a file exists.
pub fn find(inst: &Installation, env: impl Fn(&str) -> Option<OsString>, is_file: impl Fn(&Path) -> bool) -> Folders {
    let managed = env(LAUNCHER_DATA_ENV).map(PathBuf::from);
    let set = |name: &str| env(name).map(|p| inst.root.join(p));
    let (data, saves) = match inst.layout {
        Layout::Dev => {
            let build = inst.root.join(crate::install::CHECKOUT_BUILD);
            let saves = inst.root.join(crate::command::CHECKOUT_PLAYER_SAVE);
            return Folders {
                config: set("MTF_CONFIG_DIR")
                    .or_else(|| managed.map(|d| d.join("config")))
                    .unwrap_or_else(|| build.join("config")),
                saves: set("MTF_SAVE_DIR").unwrap_or(saves),
                backups: set("MTF_SAVE_BACKUP_DIR")
                    .unwrap_or_else(|| inst.root.join(crate::command::CHECKOUT_SAVE_BACKUPS)),
                logs: set("MTF_LOG_DIR").unwrap_or_else(|| build.join("logs")),
                mods: set("MTF_MODS_DIR").unwrap_or_else(|| build.join("mods")),
            };
        }
        Layout::Installed => {
            let data = managed.or_else(|| prepared_data(&inst.root, &is_file)).unwrap_or_else(|| inst.root.clone());
            (data.clone(), data.join("save"))
        }
    };
    Folders {
        config: set("MTF_CONFIG_DIR").unwrap_or_else(|| data.join("config")),
        saves: set("MTF_SAVE_DIR").unwrap_or(saves),
        backups: set("MTF_SAVE_BACKUP_DIR").unwrap_or_else(|| data.join("save-backups")),
        logs: set("MTF_LOG_DIR").unwrap_or_else(|| data.join("logs")),
        mods: set("MTF_MODS_DIR").unwrap_or_else(|| data.join("mods")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn inst(layout: Layout) -> Installation {
        Installation { layout, root: "g".into(), programs: vec![], marked: true }
    }

    #[test]
    fn an_installation_keeps_its_data_where_the_runtime_does() {
        let g = Path::new("g");
        let f = find(&inst(Layout::Installed), |_| None, |_| false);
        assert_eq!((f.config, f.saves, f.logs), (g.join("config"), g.join("save"), g.join("logs")));
        assert_eq!((f.backups, f.mods), (g.join("save-backups"), g.join("mods")));
        let ready = g.join("recompdata").join("game").join("ready.json");
        let f = find(&inst(Layout::Installed), |_| None, |p| p == ready);
        assert_eq!(f.config, g.join("recompdata").join("config"));
        let f = find(&inst(Layout::Installed), |n| (n == LAUNCHER_DATA_ENV).then(|| "d".into()), |p| p == ready);
        assert_eq!(f.saves, Path::new("d").join("save"));
        // a repair under way: ready.json is gone, the preparation's state is not
        let state = g.join("recompdata").join("game").join("setup-state.json");
        let f = find(&inst(Layout::Installed), |_| None, |p| p == state);
        assert_eq!(f.saves, g.join("recompdata").join("save"));
        let own = g.join("game").join("ready.json");
        let f = find(&inst(Layout::Installed), |_| None, |p| p == state || p == own);
        assert_eq!(f.saves, g.join("save"));
    }

    #[test]
    fn a_checkout_uses_its_build_folder_and_the_players_save() {
        let build = Path::new("g").join("build");
        let f = find(&inst(Layout::Dev), |_| None, |_| false);
        assert_eq!((f.config, f.saves), (build.join("config"), build.join("save-dono")));
        assert_eq!((f.backups, f.mods), (Path::new("g").join("save-backups"), build.join("mods")));
        let f = find(&inst(Layout::Dev), |n| (n == LAUNCHER_DATA_ENV).then(|| "d".into()), |_| false);
        assert_eq!(f.config, Path::new("d").join("config"));
        let f = find(&inst(Layout::Dev), |n| (n == "MTF_CONFIG_DIR").then(|| "c".into()), |_| false);
        assert_eq!(f.config, Path::new("g").join("c"));
    }
}
