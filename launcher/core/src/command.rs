//! The game's command line: the few options the launcher must pass, then the player's own arguments unchanged.
//! Everything else is the game's to decide from its settings table, `settings.toml` and the environment, so the
//! launcher passes no player setting and no default of the table.
//! doc: docs/dev/reference/launcher.md#what-it-passes

use std::ffi::OsString;
use std::path::{Path, PathBuf};

use crate::install::{Installation, Layout};

/// An option of the game's settings table (`runtime/core/base/cfg_table.toml`) that the launcher passes. Each is a
/// command-line option without a menu row (a test below checks it against the table), so passing it never hides a
/// player's choice.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct LauncherOption {
    pub key: &'static str,
    /// Its environment variable: when it is set, the launcher passes nothing and the game reads it.
    pub env: &'static str,
}

/// `--gpu vulkan` where the game would not take Vulkan itself: a checkout or a folder without the installation marker,
/// where the table's default is `null`, the back end without a GPU (for tests). In a marked installation the table's
/// own installed default is `vulkan` (`docs/dev/reference/install-folders.md#the-defaults`), the one owner of that
/// choice there, so nothing is passed.
pub const GPU: LauncherOption = LauncherOption { key: "gpu", env: "MTF_GPU" };
pub const GPU_VALUE: &str = "vulkan";
/// `--save-dir`, only in a checkout: the player's saves apart from the tests' `build/save` (as `build/jogar.bat`
/// kept them).
pub const SAVE_DIR: LauncherOption = LauncherOption { key: "save-dir", env: "MTF_SAVE_DIR" };
pub const CHECKOUT_PLAYER_SAVE: &str = "build/save-dono";
/// `--save-backup-dir`, only in a checkout: outside `build/`, which a clean build may delete with the saves in it.
pub const SAVE_BACKUP_DIR: LauncherOption = LauncherOption { key: "save-backup-dir", env: "MTF_SAVE_BACKUP_DIR" };
pub const CHECKOUT_SAVE_BACKUPS: &str = "save-backups";
/// Every option the launcher may pass.
pub const OPTIONS: [LauncherOption; 3] = [GPU, SAVE_DIR, SAVE_BACKUP_DIR];

/// What the platform starts.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GameCommand {
    pub program: PathBuf,
    /// The arguments after the program's own name.
    pub args: Vec<OsString>,
    /// The working folder: the installation's root (the game finds a checkout's root from its own path anyway).
    pub cwd: PathBuf,
}

/// The command that starts `program` of `inst`, with the player's `extra` arguments last; `env_set` says whether an
/// environment variable is set (and not empty).
pub fn build(inst: &Installation, program: &Path, extra: &[OsString], env_set: impl Fn(&str) -> bool) -> GameCommand {
    let mut args = Vec::new();
    let mut pass = |opt: LauncherOption, value: OsString| {
        if !env_set(opt.env) && !names(extra, opt.key) {
            args.push(OsString::from(format!("--{}", opt.key)));
            args.push(value);
        }
    };
    if !inst.marked {
        pass(GPU, OsString::from(GPU_VALUE));
    }
    if inst.layout == Layout::Dev {
        pass(SAVE_DIR, inst.root.join(CHECKOUT_PLAYER_SAVE).into_os_string());
        pass(SAVE_BACKUP_DIR, inst.root.join(CHECKOUT_SAVE_BACKUPS).into_os_string());
    }
    args.extend(extra.iter().cloned());
    GameCommand { program: program.to_path_buf(), args, cwd: inst.root.clone() }
}

/// Whether the arguments give the option (`--key value` or `--key=value`, as the runtime reads them).
fn names(args: &[OsString], key: &str) -> bool {
    let bare = format!("--{key}");
    let with_value = format!("--{key}=");
    args.iter().filter_map(|a| a.to_str()).any(|a| a == bare || a.starts_with(&with_value))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dev() -> Installation {
        Installation { layout: Layout::Dev, root: PathBuf::from("r"), programs: vec![], marked: false }
    }

    /// An installation the game sees as one (the marker beside it).
    fn installed() -> Installation {
        Installation { layout: Layout::Installed, root: PathBuf::from("g"), programs: vec![], marked: true }
    }

    /// The program beside the launcher without the marker (a folder made before installations had one).
    fn unmarked() -> Installation {
        Installation { marked: false, ..installed() }
    }

    fn os(list: &[&str]) -> Vec<OsString> {
        list.iter().map(OsString::from).collect()
    }

    fn save() -> OsString {
        PathBuf::from("r").join(CHECKOUT_PLAYER_SAVE).into_os_string()
    }

    fn backups() -> OsString {
        PathBuf::from("r").join(CHECKOUT_SAVE_BACKUPS).into_os_string()
    }

    /// What a checkout passes for the saves: `save` false when the player or the environment gave `--save-dir`.
    fn saves(save_dir: bool) -> Vec<OsString> {
        let mut v = if save_dir { vec!["--save-dir".into(), save()] } else { vec![] };
        v.extend(["--save-backup-dir".into(), backups()]);
        v
    }

    #[test]
    fn a_checkout_plays_with_vulkan_on_the_players_save() {
        let c = build(&dev(), Path::new("r/build/bin/avx2/mtf-recomp.exe"), &[], |_| false);
        assert_eq!(c.args, [os(&["--gpu", "vulkan"]), saves(true)].concat());
        assert_eq!(c.cwd, PathBuf::from("r"));
        assert_eq!(c.program, PathBuf::from("r/build/bin/avx2/mtf-recomp.exe"));
    }

    #[test]
    fn an_installation_passes_nothing_the_game_takes_itself() {
        let c = build(&installed(), Path::new("g/mtf-recomp.exe"), &[], |_| false);
        assert!(c.args.is_empty(), "{:?}", c.args);
        assert_eq!(c.cwd, PathBuf::from("g"));
        // without the marker the game's default stays null: the gpu is passed, as before installations had one
        let c = build(&unmarked(), Path::new("g/mtf-recomp.exe"), &[], |_| false);
        assert_eq!(c.args, os(&["--gpu", "vulkan"]));
    }

    #[test]
    fn the_players_arguments_come_last_unchanged() {
        let extra = os(&["--fullscreen", "1", "a b", "--seconds=5"]);
        let c = build(&installed(), Path::new("g/mtf-recomp.exe"), &extra, |_| false);
        assert_eq!(c.args, extra);
        let c = build(&unmarked(), Path::new("g/mtf-recomp.exe"), &extra, |_| false);
        assert_eq!(c.args, os(&["--gpu", "vulkan", "--fullscreen", "1", "a b", "--seconds=5"]));
    }

    #[test]
    fn an_option_the_player_gives_is_not_passed_again() {
        let c = build(&dev(), Path::new("p"), &os(&["--gpu", "null"]), |_| false);
        assert_eq!(c.args, [saves(true), os(&["--gpu", "null"])].concat());
        let c = build(&dev(), Path::new("p"), &os(&["--save-dir=x"]), |_| false);
        assert_eq!(c.args, [os(&["--gpu", "vulkan"]), saves(false), os(&["--save-dir=x"])].concat());
        // a longer key that starts the same is another option
        let c = build(&unmarked(), Path::new("p"), &os(&["--gpu-x"]), |_| false);
        assert_eq!(c.args, os(&["--gpu", "vulkan", "--gpu-x"]));
    }

    #[test]
    fn an_option_the_environment_sets_is_left_to_it() {
        let c = build(&dev(), Path::new("p"), &[], |e| e == "MTF_GPU");
        assert_eq!(c.args, saves(true));
        let c = build(&dev(), Path::new("p"), &[], |e| e == "MTF_SAVE_DIR");
        assert_eq!(c.args, [os(&["--gpu", "vulkan"]), saves(false)].concat());
    }

    /// Each option is the table's, with its variable, a command-line option without a row (not a player setting),
    /// and the value passed is one the table accepts.
    #[test]
    fn the_options_are_the_tables_and_no_player_setting() {
        let table = std::fs::read_to_string(crate::repo_file("runtime/core/base/cfg_table.toml")).unwrap();
        let options: Vec<&str> = table.split("[[option]]").skip(1).collect();
        for opt in OPTIONS {
            let key = format!("key = \"{}\"", opt.key);
            let block = options.iter().find(|b| b.lines().any(|l| l == key)).expect("the option is in the table");
            assert!(block.lines().any(|l| l == format!("env = \"{}\"", opt.env)), "{}: its variable", opt.key);
            assert!(!table.contains(&format!("setting = \"{}\"", opt.key)), "{} has a menu row", opt.key);
        }
        let gpu = options.iter().find(|b| b.contains("key = \"gpu\"")).unwrap();
        assert!(gpu.contains("vulkan"), "the table's gpu option names vulkan");
        // the one owner of Vulkan in an installation: the table's installed default, which this launcher relies on
        assert!(gpu.lines().any(|l| l == format!("installed = \"{GPU_VALUE}\"")), "the gpu option's installed value");
    }
}
