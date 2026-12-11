//! Finding the installation: the two layouts, the game's program in each, and the CPU variant to run.
//! doc: docs/dev/reference/launcher.md#finding-the-game

use std::path::{Path, PathBuf};

/// Where the launcher sits.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Layout {
    /// A checkout: the launcher in `<root>/build/`, the game in `build/bin/<variant>/`, `<root>` holding
    /// `ARCHITECTURE.md` (the marker the runtime itself looks for to find its project folder).
    Dev,
    /// An installation: the game's program beside the launcher (`Installation::marked` says whether the game sees an
    /// installation too).
    Installed,
}

/// A CPU variant of the build (`docs/dev/reference/build.md#cpu-variants`; `tools/build/build.py`'s `VARIANTS`,
/// which a test below keeps equal to this table).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Variant {
    pub name: &'static str,
    /// The x86-64 level its code needs (`cpu::level`).
    pub level: u8,
}

/// Newest first: the first variant this processor can run that is built is chosen.
pub const VARIANTS: [Variant; 2] = [Variant { name: "avx2", level: 3 }, Variant { name: "noavx2", level: 2 }];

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
    /// The program to run, and its variant in a checkout (an installation has one program, made for it).
    Game { program: PathBuf, variant: Option<&'static str> },
    /// None of the installation's programs exists.
    NoGame,
    /// Programs exist, but none of a variant this processor can run; `built` is one of them.
    CpuCannot { level: u8, built: PathBuf },
}

/// The installation of a launcher in `launcher_dir`, on a processor of x86-64 level `cpu_level`; `is_file` answers
/// whether a file exists (the platform's, or a test's made-up folder).
pub fn find(launcher_dir: &Path, cpu_level: u8, is_file: impl Fn(&Path) -> bool) -> (Installation, Found) {
    if let Some(root) = checkout_root(launcher_dir, &is_file) {
        let programs: Vec<PathBuf> =
            VARIANTS.iter().map(|v| launcher_dir.join("bin").join(variant_folder(v.name)).join(GAME_PROGRAM)).collect();
        let found = choose(cpu_level, &programs, &is_file);
        return (Installation { layout: Layout::Dev, root: root.to_path_buf(), programs, marked: false }, found);
    }
    let program = launcher_dir.join(GAME_PROGRAM);
    let found = if !is_file(&program) {
        Found::NoGame
    } else if cpu_level < oldest_level() {
        Found::CpuCannot { level: cpu_level, built: program.clone() }
    } else {
        Found::Game { program: program.clone(), variant: None }
    };
    let marked = is_file(&launcher_dir.join(INSTALL_MARKER));
    let inst =
        Installation { layout: Layout::Installed, root: launcher_dir.to_path_buf(), programs: vec![program], marked };
    (inst, found)
}

/// The level the oldest variant needs: below it no build of the game runs.
pub fn oldest_level() -> u8 {
    VARIANTS.iter().map(|v| v.level).min().unwrap_or(u8::MAX)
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

/// The checkout's root when the launcher sits in a checkout's `build/`.
fn checkout_root<'a>(launcher_dir: &'a Path, is_file: &impl Fn(&Path) -> bool) -> Option<&'a Path> {
    let named_build = launcher_dir.file_name().is_some_and(|n| n == CHECKOUT_BUILD);
    let root = launcher_dir.parent().filter(|r| !r.as_os_str().is_empty())?;
    (named_build && is_file(&root.join(CHECKOUT_MARKER))).then_some(root)
}

/// The variant's folder under `build/bin` (`tools/build/build.py`: `linux-<variant>` on Linux).
fn variant_folder(name: &str) -> String {
    if cfg!(windows) { name.to_string() } else { format!("linux-{name}") }
}

/// The newest built variant the processor runs; else why there is none.
fn choose(level: u8, programs: &[PathBuf], is_file: &impl Fn(&Path) -> bool) -> Found {
    let built: Vec<&PathBuf> = programs.iter().filter(|p| is_file(p)).collect();
    for (v, p) in VARIANTS.iter().zip(programs) {
        if v.level <= level && built.contains(&p) {
            return Found::Game { program: p.clone(), variant: Some(v.name) };
        }
    }
    match built.first() {
        Some(p) => Found::CpuCannot { level, built: (*p).clone() },
        None => Found::NoGame,
    }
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

    fn dev(variant: &str) -> String {
        let folder = variant_folder(variant);
        format!("r/build/bin/{folder}/{GAME_PROGRAM}")
    }

    #[test]
    fn a_checkout_picks_the_newest_variant_the_cpu_runs() {
        let fs = files(&["r/ARCHITECTURE.md", &dev("avx2"), &dev("noavx2")]);
        let (inst, found) = find(Path::new("r/build"), 3, &fs);
        assert_eq!(inst.layout, Layout::Dev);
        assert_eq!(inst.root, PathBuf::from("r"));
        assert_eq!(inst.programs, vec![PathBuf::from(dev("avx2")), PathBuf::from(dev("noavx2"))]);
        assert_eq!(found, Found::Game { program: PathBuf::from(dev("avx2")), variant: Some("avx2") });
        // without AVX2 (level 2): noavx2
        let (_, found) = find(Path::new("r/build"), 2, &fs);
        assert_eq!(found, Found::Game { program: PathBuf::from(dev("noavx2")), variant: Some("noavx2") });
    }

    #[test]
    fn only_one_variant_runs_only_when_the_cpu_can() {
        let only_noavx2 = files(&["r/ARCHITECTURE.md", &dev("noavx2")]);
        let (_, found) = find(Path::new("r/build"), 3, &only_noavx2);
        assert_eq!(found, Found::Game { program: PathBuf::from(dev("noavx2")), variant: Some("noavx2") });
        let only_avx2 = files(&["r/ARCHITECTURE.md", &dev("avx2")]);
        let (_, found) = find(Path::new("r/build"), 2, &only_avx2);
        assert_eq!(found, Found::CpuCannot { level: 2, built: PathBuf::from(dev("avx2")) });
        // below x86-64-v2 no variant runs, whichever is built
        let (_, found) = find(Path::new("r/build"), 1, &only_noavx2);
        assert_eq!(found, Found::CpuCannot { level: 1, built: PathBuf::from(dev("noavx2")) });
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
        let (inst, found) = find(Path::new("g"), 2, files(&[&program]));
        assert_eq!(inst.layout, Layout::Installed);
        assert_eq!(inst.root, PathBuf::from("g"));
        assert_eq!(found, Found::Game { program: PathBuf::from(&program), variant: None });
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
        // below the oldest variant's level the installed program cannot run either
        let (_, found) = find(Path::new("g"), 1, files(&[&program]));
        assert_eq!(found, Found::CpuCannot { level: 1, built: PathBuf::from(&program) });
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

    #[test]
    fn variants_are_newest_first() {
        assert!(VARIANTS.windows(2).all(|w| w[0].level > w[1].level));
        assert_eq!(oldest_level(), 2);
    }

    /// The table is the build's: `VARIANTS = {"avx2": ("-march=x86-64-v3", 3), ...}` in tools/build/build.py.
    #[test]
    fn variants_are_the_builds() {
        let build = std::fs::read_to_string(crate::repo_file("tools/build/build.py")).unwrap();
        let line = build.lines().find(|l| l.starts_with("VARIANTS = {")).expect("build.py names its VARIANTS");
        for v in VARIANTS {
            let entry = format!("\"{}\": (\"-march=x86-64-v{}\", {})", v.name, v.level, v.level);
            assert!(line.contains(&entry), "build.py's VARIANTS has no {entry}: {line}");
        }
        assert_eq!(line.matches("-march=").count(), VARIANTS.len(), "build.py has a variant the launcher lacks");
    }
}
