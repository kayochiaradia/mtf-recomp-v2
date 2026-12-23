//! Finding the installation: the two layouts, the game's program in each, and whether this processor runs it.
//! doc: docs/dev/reference/launcher.md#finding-the-game

use std::path::{Path, PathBuf};

/// Where the launcher sits.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Layout {
    /// A checkout: the launcher in `<root>/build/`, the game in `build/bin/avx2/`, `<root>` holding
    /// `ARCHITECTURE.md` (the marker the runtime itself looks for to find its project folder).
    Dev,
    /// An installation: the game's program beside the launcher (`Installation::marked` says whether the game sees an
    /// installation too).
    Installed,
}

/// The x86-64 level the game's code needs (`cpu::level`): x86-64-v3, the one level the project builds
/// (`docs/dev/reference/build.md#the-cpu-level`; `runtime/app/cpucheck.h` `MTF_CPU_LEVEL`, which a test keeps equal).
pub const GAME_LEVEL: u8 = 3;
/// The build's folder under a checkout's `build/bin` (`tools/cpu/toolchain.py` `BUILD`, which a test keeps equal).
pub const BUILD_FOLDER: &str = "avx2";

/// The game's program.
pub const GAME_PROGRAM: &str = if cfg!(windows) { "mtf-recomp.exe" } else { "mtf-recomp" };
/// A checkout's root holds it (`runtime/core/base/folders.h` `FOLDERS_CHECKOUT_FILE`: the game looks for the same
/// file).
pub const CHECKOUT_MARKER: &str = "ARCHITECTURE.md";
/// Beside the game's program, the runtime's own installation marker (`runtime/core/base/folders.h` `FOLDERS_MARKER`,
/// which a test keeps equal): with it the game takes an installation's folders and defaults by itself
/// (`docs/dev/reference/install-folders.md`).
pub const INSTALL_MARKER: &str = "mtf-recomp-install.txt";
/// The folder a checkout's launcher sits in.
pub const CHECKOUT_BUILD: &str = "build";

/// The installation the launcher belongs to, whether its game is there or not.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Installation {
    pub layout: Layout,
    /// The game's working folder: the checkout's root (as `build/jogar.bat` did), or the installation's folder.
    pub root: PathBuf,
    /// Every game program this installation may run, built or not: a running one is found by these (one instance).
    pub programs: Vec<PathBuf>,
    /// `INSTALL_MARKER` is beside the program: the game takes an installation's defaults (Vulkan among them) itself.
    pub marked: bool,
}

/// What `find` found to run.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Found {
    /// The program to run.
    Game { program: PathBuf },
    /// The installation's program does not exist.
    NoGame,
    /// The program exists, but this processor (of x86-64 level `level`) is below [`GAME_LEVEL`]: no build runs on it.
    CpuCannot { level: u8 },
}

/// The installation of a launcher in `launcher_dir`, on a processor of x86-64 level `cpu_level`; `is_file` answers
/// whether a file exists (the platform's, or a test's made-up folder).
pub fn find(launcher_dir: &Path, cpu_level: u8, is_file: impl Fn(&Path) -> bool) -> (Installation, Found) {
    let (layout, root, program, marked) = match checkout_root(launcher_dir, &is_file) {
        Some(root) => (Layout::Dev, root, launcher_dir.join("bin").join(build_folder()).join(GAME_PROGRAM), false),
        None => (
            Layout::Installed,
            launcher_dir,
            launcher_dir.join(GAME_PROGRAM),
            is_file(&launcher_dir.join(INSTALL_MARKER)),
        ),
    };
    let found = if !is_file(&program) {
        Found::NoGame
    } else if cpu_level < GAME_LEVEL {
        Found::CpuCannot { level: cpu_level }
    } else {
        Found::Game { program: program.clone() }
    };
    (Installation { layout, root: root.to_path_buf(), programs: vec![program], marked }, found)
}

/// A path as the system compares it: on Windows without the `\\?\` prefix, with `\` separators and in lower case
/// (its file names are not case-sensitive). The one-instance rule compares the installation and the running programs
/// with it.
pub fn path_key(p: &Path) -> String {
    let s = p.to_string_lossy();
    if cfg!(windows) {
        let s = s.strip_prefix(r"\\?\").unwrap_or(&s);
        s.replace('/', "\\").to_lowercase()
    } else {
        s.into_owned()
    }
}

/// The installation's name for the one-instance lock: a hash of its folder (FNV-1a, 64 bits), so two checkouts or two
/// installations each have their own.
pub fn instance_key(inst: &Installation) -> String {
    let hash = path_key(&inst.root)
        .bytes()
        .fold(0xcbf2_9ce4_8422_2325_u64, |h, b| (h ^ u64::from(b)).wrapping_mul(0x0000_0100_0000_01b3));
    format!("MTF-Recomp-launcher-{hash:016x}")
}

/// The window's own lock beside it: an open window does not keep `--play` (Steam, a shortcut) from starting the game.
pub fn window_key(inst: &Installation) -> String {
    instance_key(inst) + "-window"
}

/// The checkout's root when the launcher sits in a checkout's `build/`.
fn checkout_root<'a>(launcher_dir: &'a Path, is_file: &impl Fn(&Path) -> bool) -> Option<&'a Path> {
    let named_build = launcher_dir.file_name().is_some_and(|n| n == CHECKOUT_BUILD);
    let root = launcher_dir.parent().filter(|r| !r.as_os_str().is_empty())?;
    (named_build && is_file(&root.join(CHECKOUT_MARKER))).then_some(root)
}

/// The build's folder under `build/bin` (`tools/build/build.py`: `linux-avx2` on Linux).
fn build_folder() -> String {
    if cfg!(windows) { BUILD_FOLDER.to_string() } else { format!("linux-{BUILD_FOLDER}") }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashSet;

    /// A made-up file system: the files that exist.
    fn files(list: &[&str]) -> impl Fn(&Path) -> bool + use<> {
        let set: HashSet<PathBuf> = list.iter().map(PathBuf::from).collect();
        move |p: &Path| set.contains(p)
    }

    fn dev() -> String {
        format!("r/build/bin/{}/{GAME_PROGRAM}", build_folder())
    }

    #[test]
    fn a_checkout_runs_its_build() {
        let fs = files(&["r/ARCHITECTURE.md", &dev()]);
        let (inst, found) = find(Path::new("r/build"), 3, &fs);
        assert_eq!(inst.layout, Layout::Dev);
        assert_eq!(inst.root, PathBuf::from("r"));
        assert_eq!(inst.programs, vec![PathBuf::from(dev())]);
        assert_eq!(found, Found::Game { program: PathBuf::from(dev()) });
    }

    #[test]
    fn a_processor_below_x86_64_v3_runs_no_build() {
        let checkout = files(&["r/ARCHITECTURE.md", &dev()]);
        for level in [1, 2] {
            let (_, found) = find(Path::new("r/build"), level, &checkout);
            assert_eq!(found, Found::CpuCannot { level });
        }
        let program = format!("g/{GAME_PROGRAM}");
        let (_, found) = find(Path::new("g"), 2, files(&[&program]));
        assert_eq!(found, Found::CpuCannot { level: 2 });
        // nothing built: that is said first, whatever the processor
        let (_, found) = find(Path::new("r/build"), 1, files(&["r/ARCHITECTURE.md"]));
        assert_eq!(found, Found::NoGame);
    }

    #[test]
    fn a_checkout_without_a_build_has_no_game() {
        let (inst, found) = find(Path::new("r/build"), 3, files(&["r/ARCHITECTURE.md"]));
        assert_eq!(inst.layout, Layout::Dev);
        assert_eq!(found, Found::NoGame);
    }

    #[test]
    fn an_installation_has_its_program_beside_the_launcher() {
        let program = format!("g/{GAME_PROGRAM}");
        let (inst, found) = find(Path::new("g"), 3, files(&[&program]));
        assert_eq!(inst.layout, Layout::Installed);
        assert_eq!(inst.root, PathBuf::from("g"));
        assert_eq!(found, Found::Game { program: PathBuf::from(&program) });
        assert!(!inst.marked, "no marker: the game does not see an installation");
        let (inst, found) = find(Path::new("g"), 3, files(&[]));
        assert_eq!(inst.programs, vec![PathBuf::from(&program)]);
        assert_eq!(found, Found::NoGame);
        let marker = format!("g/{INSTALL_MARKER}");
        let (inst, _) = find(Path::new("g"), 3, files(&[&program, &marker]));
        assert!(inst.marked);
        // a checkout never counts as marked, whatever lies in build/
        let (inst, _) =
            find(Path::new("r/build"), 3, files(&["r/ARCHITECTURE.md", &format!("r/build/{INSTALL_MARKER}")]));
        assert!(inst.layout == Layout::Dev && !inst.marked);
    }

    #[test]
    fn paths_compare_as_the_system_compares_them() {
        if cfg!(windows) {
            assert_eq!(path_key(Path::new(r"\\?\C:\Games\MTF/Mtf-Recomp.EXE")), r"c:\games\mtf\mtf-recomp.exe");
        } else {
            assert_eq!(path_key(Path::new("/games/MTF/mtf-recomp")), "/games/MTF/mtf-recomp");
        }
    }

    #[test]
    fn each_installation_has_its_own_instance_key() {
        let at = |root: &str| Installation {
            layout: Layout::Installed,
            root: PathBuf::from(root),
            programs: vec![],
            marked: true,
        };
        let a = instance_key(&at("/games/a"));
        assert_eq!(a, instance_key(&at("/games/a")));
        assert_ne!(a, instance_key(&at("/games/b")));
        assert!(a.starts_with("MTF-Recomp-launcher-") && a.len() == "MTF-Recomp-launcher-".len() + 16);
        // FNV-1a of nothing is its offset basis: the hash is the documented one
        let empty = instance_key(&at(""));
        assert_eq!(empty, "MTF-Recomp-launcher-cbf29ce484222325");
    }

    #[test]
    fn a_checkout_needs_both_the_marker_and_the_build_folder() {
        // the marker one level up, but the launcher not in a folder named build: an installation
        let (inst, _) = find(Path::new("r/games"), 3, files(&["r/ARCHITECTURE.md"]));
        assert_eq!(inst.layout, Layout::Installed);
        // a folder named build without the marker: an installation too
        let (inst, _) = find(Path::new("r/build"), 3, files(&[]));
        assert_eq!(inst.layout, Layout::Installed);
        // a launcher at a drive's root has no parent
        let (inst, _) = find(Path::new("build"), 3, files(&["ARCHITECTURE.md"]));
        assert_eq!(inst.layout, Layout::Installed);
    }

    /// The markers are the runtime's (`#define FOLDERS_MARKER "..."` and `FOLDERS_CHECKOUT_FILE` in folders.h).
    #[test]
    fn the_markers_are_the_runtimes() {
        let h = std::fs::read_to_string(crate::repo_file("runtime/core/base/folders.h")).unwrap();
        assert!(h.contains(&format!("#define FOLDERS_MARKER \"{INSTALL_MARKER}\"")), "folders.h's FOLDERS_MARKER");
        assert!(h.contains(&format!("#define FOLDERS_CHECKOUT_FILE \"{CHECKOUT_MARKER}\"")), "FOLDERS_CHECKOUT_FILE");
    }

    /// The level and the folder are the build's: `MARCH` and `BUILD` in tools/cpu/toolchain.py, `MTF_CPU_LEVEL` in
    /// runtime/app/cpucheck.h.
    #[test]
    fn the_level_and_the_folder_are_the_builds() {
        let tools = std::fs::read_to_string(crate::repo_file("tools/cpu/toolchain.py")).unwrap();
        let has = |line: String| tools.lines().any(|l| l.trim_end() == line);
        assert!(has(format!("MARCH = '-march=x86-64-v{GAME_LEVEL}'")), "toolchain.py's MARCH");
        assert!(has(format!("BUILD = '{BUILD_FOLDER}'")), "toolchain.py's BUILD");
        let h = std::fs::read_to_string(crate::repo_file("runtime/app/cpucheck.h")).unwrap();
        assert!(h.contains(&format!("#define MTF_CPU_LEVEL {GAME_LEVEL} ")), "cpucheck.h's MTF_CPU_LEVEL");
    }
}
