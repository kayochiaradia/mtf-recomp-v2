//! A save made elsewhere (an emulator, a console backup tool, another folder of this game) becomes the player's: found
//! below the folder they pick, written as the next commit of the runtime's store, after a copy of the save it replaces.
//! doc: docs/dev/reference/saves.md#a-save-from-elsewhere
//!
//! What it does follows mkw-recomp's `tools/prepare/saves.py` @ 2e0e9939 (MIT, Copyright (c) 2026 Adrià): the search
//! below the folder, the newest of several, the backup first and the refusals. The code is ours, for this store.

use std::fs::{self, File};
use std::hash::{BuildHasher, RandomState};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use crate::zip::{self, Entry};

/// The one file of the game's save.
pub const SAVE_FILE: &str = "save400.dat";
/// The game's program id, the folder of its saves (`recomp/versions.py`).
pub const PROGRAM: &str = "0400D4201C6EA000";
/// How far below the picked folder a save may be: Eden keeps it seven down (nand/user/save/0/user/title/file).
const DEPTH: usize = 8;
/// Where mkw-recomp and the ports made from it keep a run's working copy: newer than the save, and not one.
const WORKING: &str = "save-tx";
/// The name of the store's last commit (`runtime/sdk/fs/save_store.c`).
const CURRENT: &str = "current";

#[derive(Debug, PartialEq, Eq)]
pub struct Imported {
    /// The save's file, or the archive it was in.
    pub from: PathBuf,
    /// Where the save it replaced is; none when there was none.
    pub backup: Option<PathBuf>,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Refused {
    /// No save of the game in the folder.
    NoSave,
    /// Only the player's own save.
    Own,
    /// The game has the save open.
    Running,
    Io(String),
}

impl From<io::Error> for Refused {
    fn from(e: io::Error) -> Refused {
        Refused::Io(e.to_string())
    }
}

/// Finds a save below `source` and makes it the player's in `saves`; the one before goes to `backups`. The game must
/// not be running: while it has the save open this is refused. Nothing of the player's save has changed when it is refused.
pub fn import(source: &Path, saves: &Path, backups: &Path) -> Result<Imported, Refused> {
    let own = fs::canonicalize(saves).ok();
    let mut found = Vec::new();
    search(source, DEPTH, &mut found);
    let all = found.len();
    found.retain(|f| own.as_ref().is_none_or(|own| fs::canonicalize(&f.0).is_ok_and(|f| !f.starts_with(own))));
    let newest = found.into_iter().max_by_key(|f| fs::metadata(&f.0).and_then(|m| m.modified()).unwrap_or(UNIX_EPOCH));
    let (from, packed) = newest.ok_or(if all > 0 { Refused::Own } else { Refused::NoSave })?;
    let data = match packed {
        Some(entry) => zip::read(&from, &entry)?,
        None => fs::read(&from)?,
    };

    let account = format!("account-{}", user(saves)?);
    let store = saves.join(PROGRAM).join(&account);
    fs::create_dir_all(&store)?;
    let _held = hold(&store)?;
    let commit = commit(&store)?;
    let backup = match commit {
        Some(n) if fs::read_dir(store.join(format!("c{n}")))?.next().is_some() => {
            Some(back_up(&store.join(format!("c{n}")), &backups.join(PROGRAM).join(&account))?)
        }
        _ => None,
    };
    let next = (commit.map_or(0, |n| n.wrapping_add(1))..).map(|n| format!("c{n}")).find(|c| !store.join(c).exists());
    let next = next.ok_or_else(|| Refused::Io(CURRENT.into()))?;
    // made whole beside the store: the game takes a `c0` alone in it for its own first commit
    let new = beside(&store, "new");
    let made = make(&new, &data).and_then(|()| fs::rename(&new, store.join(&next)));
    // the store changes here, in one step, as at the game's own commits
    if let Err(e) = made.and_then(|()| replace(&store.join(CURRENT), next.as_bytes())) {
        let _ = fs::remove_dir_all(&new);
        let _ = fs::remove_dir_all(store.join(&next)); // ours: no folder had this name
        return Err(e.into());
    }
    Ok(Imported { from, backup })
}

fn beside(store: &Path, ending: &str) -> PathBuf {
    let mut name = store.as_os_str().to_owned();
    name.push(".");
    name.push(ending);
    name.into()
}

fn make(new: &Path, data: &[u8]) -> io::Result<()> {
    match fs::remove_dir_all(new) {
        Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(e),
        _ => fs::create_dir(new)?, // what an import cut short left is gone
    }
    write(&new.join(SAVE_FILE), data)
}

/// A save's file, or the archive and which of its files.
type Found = (PathBuf, Option<Entry>);

/// The save files below `dir`, in a `.zip` too. A folder of this game's own store (`current` names a commit) holds
/// one: that commit's.
fn search(dir: &Path, depth: usize, found: &mut Vec<Found>) {
    let named = fs::read_to_string(dir.join(CURRENT)).ok().filter(|n| number(n).is_some());
    if let Some(name) = named {
        let file = dir.join(name).join(SAVE_FILE);
        if holds_data(&file) {
            found.push((file, None));
        }
        return;
    }
    let file = dir.join(SAVE_FILE);
    if holds_data(&file) {
        found.push((file, None));
    }
    // a folder that cannot be read has no save to offer; links are not followed (they may lead back)
    for entry in fs::read_dir(dir).into_iter().flatten().flatten() {
        let (path, kind) = (entry.path(), entry.file_type());
        if kind.as_ref().is_ok_and(|t| t.is_dir()) {
            if depth > 0 && entry.file_name() != WORKING {
                search(&path, depth - 1, found);
            }
        } else if path.extension().is_some_and(|e| e.eq_ignore_ascii_case("zip"))
            && let Some(save) = zip::newest(&path, packed_save)
        {
            found.push((path, Some(save)));
        }
    }
}

/// An archive's file is a save, by its path: not a run's working copy, of this store or the other ports'.
fn packed_save(path: &str) -> bool {
    let mut parts = path.rsplit('/');
    parts.next() == Some(SAVE_FILE) && !parts.any(|p| p == WORKING || p.starts_with("working"))
}

fn holds_data(file: &Path) -> bool {
    fs::metadata(file).is_ok_and(|m| m.is_file() && m.len() > 0)
}

/// The number of a commit's name: c and a canonical decimal, as the store checks it.
fn number(name: &str) -> Option<u32> {
    let n: u32 = name.strip_prefix('c')?.parse().ok()?;
    (name == format!("c{n}")).then_some(n)
}

/// The store's last commit; none in a store the game has not written. One the game would refuse is refused here too.
fn commit(store: &Path) -> Result<Option<u32>, Refused> {
    match fs::read_to_string(store.join(CURRENT)) {
        Ok(name) => match number(&name) {
            Some(n) if store.join(&name).is_dir() => Ok(Some(n)),
            _ => Err(Refused::Io(format!("{}: {name:?}", store.join(CURRENT).display()))),
        },
        Err(e) if e.kind() == io::ErrorKind::NotFound && untouched(store)? => Ok(None),
        Err(e) => Err(Refused::Io(format!("{}: {e}", store.join(CURRENT).display()))),
    }
}

/// A store without `current` has nothing, or what an interrupted first open leaves (`first_entry` in `save_store.c`).
fn untouched(store: &Path) -> io::Result<bool> {
    for entry in fs::read_dir(store)? {
        let entry = entry?;
        if entry.file_name() != if entry.file_type()?.is_dir() { "c0" } else { "current.tmp" } {
            return Ok(false);
        }
    }
    Ok(true)
}

/// A copy the game's own backups never replace: their names are dates (`save_backup.c`).
fn back_up(commit: &Path, to: &Path) -> io::Result<PathBuf> {
    fs::create_dir_all(to)?;
    let mut n = 1;
    let dir = loop {
        let dir = to.join(format!("before-import-{n}"));
        match fs::create_dir(&dir) {
            Ok(()) => break dir,
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists => n += 1,
            Err(e) => return Err(e),
        }
    };
    copy_tree(commit, &dir)?;
    Ok(dir)
}

fn copy_tree(from: &Path, to: &Path) -> io::Result<()> {
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let target = to.join(entry.file_name());
        if entry.file_type()?.is_dir() {
            fs::create_dir(&target)?;
            copy_tree(&entry.path(), &target)?;
        } else {
            write(&target, &fs::read(entry.path())?)?;
        }
    }
    Ok(())
}

/// The player's user id in hex, from the profile the game made; before its first run, a new one, which it then keeps
/// (`runtime/sdk/services/account_store.c`).
fn user(saves: &Path) -> Result<String, Refused> {
    let path = saves.join("account").join("profile.bin");
    let mut profile = Vec::new();
    match File::open(&path) {
        Ok(f) => {
            f.take(PROFILE as u64 + 1).read_to_end(&mut profile)?;
        }
        Err(e) if e.kind() == io::ErrorKind::NotFound => (),
        Err(e) => return Err(e.into()),
    }
    if profile.len() != PROFILE || profile[..16].iter().all(|b| *b == 0) || !profile[0x18..].contains(&0) {
        profile = new_profile();
        fs::create_dir_all(saves.join("account"))?;
        replace(&path, &profile)?;
    }
    Ok(profile[..16].iter().map(|b| format!("{b:02x}")).collect())
}

const PROFILE: usize = 0x38;

fn new_profile() -> Vec<u8> {
    let now = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs());
    // std's hash keys come from the system's random source
    let random = || RandomState::new().hash_one(now).to_le_bytes();
    let mut p = [random(), random(), now.to_le_bytes()].concat();
    p[0] |= 1; // never the zero id
    p.extend(b"Player");
    p.resize(PROFILE, 0);
    p
}

/// The lock the game holds while it has the save open (`plat_file_lock`), until this is dropped. Where no lock can be
/// made there is none, as for the game.
fn hold(store: &Path) -> Result<Option<File>, Refused> {
    let path = beside(store, "lock");
    let mut options = File::options();
    options.write(true).create(true).truncate(false);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        const DELETE_ON_CLOSE: u32 = 0x0400_0000;
        const SHARING_VIOLATION: i32 = 32;
        match options.share_mode(0).custom_flags(DELETE_ON_CLOSE).open(path) {
            Err(e) if e.raw_os_error() == Some(SHARING_VIOLATION) => Err(Refused::Running),
            file => Ok(file.ok()),
        }
    }
    #[cfg(not(windows))]
    {
        let Ok(file) = options.open(path) else { return Ok(None) };
        match file.try_lock() {
            Err(fs::TryLockError::WouldBlock) => Err(Refused::Running),
            Err(fs::TryLockError::Error(_)) => Ok(None),
            Ok(()) => Ok(Some(file)),
        }
    }
}

fn write(path: &Path, data: &[u8]) -> io::Result<()> {
    let mut f = File::create(path)?;
    f.write_all(data)?;
    f.sync_all()
}

fn replace(path: &Path, data: &[u8]) -> io::Result<()> {
    let tmp = path.with_extension("tmp");
    write(&tmp, data)?;
    fs::rename(&tmp, path)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    struct Dir(PathBuf);
    impl Drop for Dir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }
    fn dir(name: &str) -> Dir {
        let d = std::env::temp_dir().join(format!("mtf-import-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        Dir(d)
    }
    fn put(root: &Path, at: &str, data: &[u8]) -> PathBuf {
        let p = root.join(at);
        fs::create_dir_all(p.parent().unwrap()).unwrap();
        fs::write(&p, data).unwrap();
        p
    }
    fn age(file: &Path, seconds: u64) {
        let f = File::options().write(true).open(file).unwrap();
        f.set_modified(SystemTime::now() - Duration::from_secs(seconds)).unwrap();
    }
    /// The save the game would open.
    fn current(saves: &Path) -> Vec<u8> {
        let store = saves.join(PROGRAM).join(format!("account-{}", user(saves).unwrap()));
        let n = commit(&store).unwrap().unwrap();
        fs::read(store.join(format!("c{n}")).join(SAVE_FILE)).unwrap()
    }

    #[test]
    fn an_emulators_save_replaces_the_players_after_a_copy() {
        let d = dir("eden");
        let (saves, backups) = (d.0.join("save"), d.0.join("save-backups"));
        put(&d.0, "eden/nand/user/save/0000000000000000/AABB/0400D4201C6EA000/save400.dat", b"first");
        let first = import(&d.0.join("eden"), &saves, &backups).unwrap();
        assert_eq!((first.backup, current(&saves)), (None, b"first".to_vec()));
        put(&d.0, "jksv/backup/save400.dat", b"second");
        let second = import(&d.0.join("jksv"), &saves, &backups).unwrap();
        assert_eq!(current(&saves), b"second");
        assert_eq!(fs::read(second.backup.unwrap().join(SAVE_FILE)).unwrap(), b"first");
        // a copy made by an import is a save to import too, and the next copy takes another name
        let third = import(&backups, &saves, &backups).unwrap();
        assert_eq!(current(&saves), b"first");
        assert!(third.backup.unwrap().ends_with("before-import-2"));
    }

    #[test]
    fn the_newest_save_counts_and_a_store_gives_its_commit() {
        let d = dir("newest");
        let saves = d.0.join("save");
        age(&put(&d.0, "ryujinx/0000000000000001/1/save400.dat", b"older"), 9000);
        age(&put(&d.0, "ryujinx/0000000000000001/0/save400.dat", b"newer"), 60);
        import(&d.0.join("ryujinx"), &saves, &d.0.join("b")).unwrap();
        assert_eq!(current(&saves), b"newer");
        age(&put(&d.0, "port/save/00ff/save400.dat", b"saved"), 9000);
        put(&d.0, "port/save-tx/work/save400.dat", b"dropped");
        import(&d.0.join("port"), &saves, &d.0.join("b")).unwrap();
        assert_eq!(current(&saves), b"saved");
        put(&d.0, "other/account-1/current", b"c4");
        put(&d.0, "other/account-1/c4/save400.dat", b"committed");
        put(&d.0, "other/account-1/working/save400.dat", b"dropped");
        import(&d.0.join("other"), &saves, &d.0.join("b")).unwrap();
        assert_eq!(current(&saves), b"committed");
    }

    #[test]
    fn a_save_in_an_archive_is_found_and_its_newest_counts() {
        use crate::zip::tests::zip;
        let d = dir("zip");
        let (saves, b) = (d.0.join("save"), d.0.join("b"));
        let files: [(&str, u32, &[u8]); 5] = [
            ("backup/one/save400.dat", 7, b"older"),
            ("backup/two/save400.dat", 9, b"newer"),
            ("port/save-tx/save400.dat", 11, b"dropped"),
            ("port/working/save400.dat", 11, b"dropped"),
            ("notes/mysave400.dat", 12, b"another file"),
        ];
        let archive = put(&d.0, "got/friend.ZIP", &zip(&files));
        put(&d.0, "got/other.zip", b"no archive");
        assert_eq!(import(&d.0.join("got"), &saves, &b).unwrap().from, archive);
        assert_eq!(current(&saves), b"newer");
        // damaged: refused, and the player's save as it was
        let mut bad = zip(&files);
        let at = bad.windows(5).position(|w| w == b"newer").unwrap();
        bad[at] ^= 1;
        put(&d.0, "got/friend.ZIP", &bad);
        assert!(matches!(import(&d.0.join("got"), &saves, &b), Err(Refused::Io(_))));
        assert_eq!(current(&saves), b"newer");
    }

    #[test]
    fn a_refusal_changes_nothing() {
        let d = dir("refused");
        let (saves, b) = (d.0.join("save"), d.0.join("b"));
        put(&d.0, "a/save400.dat", b"mine");
        put(&d.0, "empty/save400.dat", b"");
        import(&d.0.join("a"), &saves, &b).unwrap();
        assert_eq!(import(&d.0.join("empty"), &saves, &b), Err(Refused::NoSave));
        assert_eq!(import(&d.0.join("nowhere"), &saves, &b), Err(Refused::NoSave));
        assert_eq!(import(&saves, &saves, &b), Err(Refused::Own));
        assert!(current(&saves) == b"mine" && !b.exists());
        // a store the game itself would refuse is not written over
        let store = saves.join(PROGRAM).join(format!("account-{}", user(&saves).unwrap()));
        fs::write(store.join(CURRENT), "c9").unwrap();
        assert!(matches!(import(&d.0.join("a"), &saves, &b), Err(Refused::Io(_))));
        assert_eq!(fs::read_to_string(store.join(CURRENT)).unwrap(), "c9");
    }

    #[test]
    fn a_first_save_cut_short_does_not_stop_the_next() {
        let d = dir("cut");
        let (saves, b) = (d.0.join("save"), d.0.join("b"));
        put(&d.0, "a/save400.dat", b"whole");
        let program = saves.join(PROGRAM);
        let account = format!("account-{}", user(&saves).unwrap());
        put(&program, &format!("{account}.new/save400.dat"), b"who");
        put(&program, &format!("{account}/c0/save400.dat"), b"who"); // by a launcher before `.new`
        import(&d.0.join("a"), &saves, &b).unwrap();
        assert_eq!(current(&saves), b"whole");
        assert!(!program.join(format!("{account}.new")).exists());
        // anything else in a store without `current` is not ours to pass over
        put(&program, &format!("{account}/c7/save400.dat"), b"x");
        fs::remove_file(program.join(&account).join(CURRENT)).unwrap();
        assert!(matches!(import(&d.0.join("a"), &saves, &b), Err(Refused::Io(_))));
    }

    #[test]
    fn a_save_the_game_has_open_is_refused() {
        let d = dir("open");
        let (saves, b) = (d.0.join("save"), d.0.join("b"));
        put(&d.0, "a/save400.dat", b"first");
        import(&d.0.join("a"), &saves, &b).unwrap();
        put(&d.0, "a/save400.dat", b"second");
        let store = saves.join(PROGRAM).join(format!("account-{}", user(&saves).unwrap()));
        let game = hold(&store).unwrap();
        assert!(game.is_some());
        assert_eq!(import(&d.0.join("a"), &saves, &b), Err(Refused::Running));
        assert!(current(&saves) == b"first" && !b.exists());
        drop(game);
        import(&d.0.join("a"), &saves, &b).unwrap();
        assert_eq!(current(&saves), b"second");
    }

    #[test]
    fn the_names_are_the_runtimes() {
        assert!(crate::repo_file("recomp/versions.py").is_file());
        assert!(fs::read_to_string(crate::repo_file("recomp/versions.py")).unwrap().contains(PROGRAM));
        let account = fs::read_to_string(crate::repo_file("runtime/sdk/services/account_store.c")).unwrap();
        assert!(account.contains("#define DEFAULT_NICKNAME \"Player\"") && new_profile().len() == PROFILE);
        assert_ne!(new_profile()[..16], new_profile()[..16]);
    }
}
