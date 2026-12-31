//! The player's mods: folders in the mods folder, each with the files of the game's archive `42` it replaces. The game
//! reads the same folder at its start (`runtime/sdk/fs/mods.c`), and `off.txt` in it for those not to use.
//! doc: docs/dev/reference/mods.md

use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{self, BufWriter, Write};
use std::path::{Path, PathBuf};

use crate::zip::{self, Entry};

/// The names of the mods that are off, one a line.
const OFF: &str = "off.txt";
const ARCHIVE: &str = "42";
/// Where an archive is unpacked, until it is whole.
const ADDING: &str = ".adding-";
const DEPTH: usize = 12;
/// An archive past these is no mod of this game (its own files are 8,671, 7.6 GB).
const MOST_FILES: usize = 20_000;
const MOST_BYTES: u64 = 16 << 30;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mod {
    pub name: String,
    pub files: usize,
    pub on: bool,
}

/// Why an archive was not added.
#[derive(Debug, PartialEq, Eq)]
pub enum Refused {
    /// It has no `42` folder with files in it.
    NoMod,
    /// A mod of this name is there.
    There(String),
    Io(String),
}

impl From<io::Error> for Refused {
    fn from(e: io::Error) -> Refused {
        Refused::Io(e.to_string())
    }
}

fn off(dir: &Path) -> Vec<String> {
    let text = fs::read_to_string(dir.join(OFF)).unwrap_or_default();
    text.trim_start_matches('\u{feff}').lines().filter(|l| !l.is_empty()).map(String::from).collect()
}

fn count(dir: &Path, depth: usize) -> usize {
    let entries = fs::read_dir(dir).into_iter().flatten().flatten();
    let of = |e: fs::DirEntry| match e.file_type() {
        Ok(t) if t.is_dir() && depth < DEPTH => count(&e.path(), depth + 1),
        Ok(t) if t.is_file() => 1,
        _ => 0,
    };
    entries.map(of).sum()
}

/// The mods in `dir`, by name: the order the game reads them in (of two that replace one file, the last wins).
pub fn list(dir: &Path) -> Vec<Mod> {
    let off = off(dir);
    let mut mods: Vec<Mod> = fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .filter(|e| e.file_type().is_ok_and(|t| t.is_dir()))
        .filter_map(|e| e.file_name().into_string().ok())
        .filter(|name| !name.starts_with('.'))
        .map(|name| {
            let at = dir.join(&name);
            let files = count(&at.join(ARCHIVE), 0) + count(&at.join("romfs").join(ARCHIVE), 0);
            Mod { files, on: !off.contains(&name), name }
        })
        .collect();
    mods.sort_by(|a, b| a.name.cmp(&b.name));
    mods
}

pub fn turn(dir: &Path, name: &str, on: bool) -> io::Result<()> {
    let mut names = off(dir);
    names.retain(|n| n != name);
    if !on {
        names.push(name.into());
    }
    let text: String = names.iter().map(|n| format!("{n}\n")).collect();
    let new = dir.join(".off.new");
    fs::write(&new, text)?;
    fs::rename(new, dir.join(OFF))
}

/// A path's element that names one file or folder on every system, and nothing above it.
fn plain(name: &str) -> bool {
    !name.is_empty()
        && !name.ends_with(['.', ' '])
        && !name.contains(|c: char| c.is_control() || r#"<>:"|?*\"#.contains(c))
        && !device(name)
}

/// A name Windows keeps for a device, with any extension: no file or folder can have it there.
fn device(name: &str) -> bool {
    let stem = name.split('.').next().unwrap_or(name).trim_end().to_ascii_uppercase();
    let port = stem.strip_prefix("COM").or_else(|| stem.strip_prefix("LPT"));
    matches!(stem.as_str(), "CON" | "NUL" | "AUX" | "PRN")
        || port.is_some_and(|n| matches!(n.as_bytes(), [b'1'..=b'9']))
}

/// The mod an archive's file belongs to (its folder's name; none: the archive is one mod) and its path in it.
fn place(path: &str) -> Option<(Option<&str>, Vec<&str>)> {
    let parts: Vec<_> = path.split('/').collect();
    let at = parts.iter().position(|p| *p == ARCHIVE)?;
    let rest = parts.get(at + 1..).filter(|r| !r.is_empty())?;
    if !rest.iter().all(|p| plain(p)) {
        return None;
    }
    let above = parts.get(..at)?;
    let above = above.strip_suffix(&["romfs"]).unwrap_or(above);
    Some((above.last().copied().filter(|n| plain(n) && !n.starts_with('.')), rest.to_vec()))
}

/// Adds the mods of a `.zip` to `dir`, and says their names. Nothing is left behind when one cannot be added.
pub fn add(archive: &Path, dir: &Path) -> Result<Vec<String>, Refused> {
    let files = zip::list(archive).ok_or(Refused::NoMod)?;
    let mut mods: BTreeMap<String, Vec<(PathBuf, Entry)>> = BTreeMap::new();
    let own = archive.file_stem().map(|s| s.to_string_lossy().trim_matches(['.', ' ']).to_string());
    let own = own.filter(|n| plain(n)).unwrap_or_else(|| "mod".into());
    let (mut n, mut bytes) = (0, 0);
    for (path, entry) in &files {
        let Some((name, rest)) = place(path) else { continue };
        (n, bytes) = (n + 1, bytes + u64::from(entry.size));
        let to = rest.iter().collect();
        mods.entry(name.unwrap_or(&own).into()).or_default().push((to, *entry));
    }
    if mods.is_empty() || n > MOST_FILES || bytes > MOST_BYTES {
        return Err(Refused::NoMod);
    }
    if mods.len() == 1 && !dir.join(&own).exists() {
        // the archive's own name says more than a folder in it
        mods = mods.into_values().map(|files| (own.clone(), files)).collect();
    }
    if let Some(name) = mods.keys().find(|n| dir.join(n).exists()) {
        return Err(Refused::There(name.clone()));
    }
    // what a launcher ended in the middle left
    for entry in fs::read_dir(dir).into_iter().flatten().flatten() {
        if entry.file_name().to_string_lossy().starts_with(ADDING) {
            let _ = fs::remove_dir_all(entry.path());
        }
    }
    let new = dir.join(format!("{ADDING}{}", std::process::id()));
    let done = unpack(archive, &mods, &new, dir);
    let _ = fs::remove_dir_all(&new); // ours: made above, empty when all went well
    done?;
    Ok(mods.into_keys().collect())
}

fn unpack(
    archive: &Path,
    mods: &BTreeMap<String, Vec<(PathBuf, Entry)>>,
    new: &Path,
    dir: &Path,
) -> Result<(), Refused> {
    for (name, files) in mods {
        for (path, entry) in files {
            let to = new.join(name).join(ARCHIVE).join(path);
            fs::create_dir_all(to.parent().unwrap_or(new))?;
            let mut out = BufWriter::new(File::create(to)?);
            zip::copy(archive, entry, &mut out)?;
            out.flush()?;
        }
    }
    all_or_none(mods.keys(), new, dir)
}

/// Moves each folder of `new` into `dir`, or none of them.
fn all_or_none<'a>(names: impl Iterator<Item = &'a String> + Clone, new: &Path, dir: &Path) -> Result<(), Refused> {
    for (done, name) in names.clone().enumerate() {
        if let Err(e) = fs::rename(new.join(name), dir.join(name)) {
            for moved in names.take(done) {
                let _ = fs::rename(dir.join(moved), new.join(moved));
            }
            return Err(e.into());
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::zip::tests::zip;

    fn folder(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("mtf-mods-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(dir.join("mods")).unwrap();
        dir
    }
    fn added(dir: &Path, file: &str, files: &[(&str, u32, &[u8])]) -> Result<Vec<String>, Refused> {
        let archive = dir.join(file);
        fs::write(&archive, zip(files)).unwrap();
        add(&archive, &dir.join("mods"))
    }

    #[test]
    fn an_archive_becomes_a_mod_whatever_folders_it_has() {
        let dir = folder("add");
        let mods = dir.join("mods");
        let names = |r: Result<Vec<String>, Refused>| r.unwrap().join("+");
        assert_eq!(names(added(&dir, "Music.zip", &[("42/snd/a.bfstm", 1, b"one"), ("read.txt", 1, b"x")])), "Music");
        assert_eq!(fs::read(mods.join("Music/42/snd/a.bfstm")).unwrap(), b"one");
        assert!(!mods.join("Music/read.txt").exists());
        assert_eq!(names(added(&dir, "v2.zip", &[("Films/romfs/42/movie/b.webm", 1, b"two")])), "v2");
        assert_eq!(fs::read(mods.join("v2/42/movie/b.webm")).unwrap(), b"two");
        let two: [(&str, u32, &[u8]); 2] = [("Red/42/a.bin", 1, b"r"), ("Blue/42/a.bin", 1, b"b")];
        assert_eq!(names(added(&dir, "Colours.zip", &two)), "Blue+Red");
        let seen: Vec<_> = list(&mods).into_iter().map(|m| (m.name, m.files, m.on)).collect();
        let want = ["Blue", "Music", "Red", "v2"].map(|n| (n.to_string(), 1, true));
        assert_eq!(seen, want);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn what_is_no_mod_or_is_there_changes_nothing() {
        let dir = folder("refuse");
        assert_eq!(added(&dir, "a.zip", &[("romfs/other/x.bin", 1, b"x")]), Err(Refused::NoMod));
        // paths that would leave the mod's folder
        for bad in ["42/../../../x.bin", "42/c:/x.bin", "42//x.bin", "42/a\u{1}/x.bin", "42/nul.txt", "42/Com1/x.bin"] {
            assert_eq!(added(&dir, "b.zip", &[(bad, 1, b"x")]), Err(Refused::NoMod), "{bad}");
        }
        fs::write(dir.join("c.zip"), b"no archive").unwrap();
        assert_eq!(add(&dir.join("c.zip"), &dir.join("mods")), Err(Refused::NoMod));
        assert_eq!(list(&dir.join("mods")), []);
        // what a launcher ended in the middle left behind goes at the next
        fs::create_dir_all(dir.join("mods/.adding-1/half/42")).unwrap();
        added(&dir, "d.zip", &[("42/x.bin", 1, b"first")]).unwrap();
        assert!(!dir.join("mods/.adding-1").exists());
        assert_eq!(added(&dir, "d.zip", &[("42/x.bin", 1, b"second")]), Err(Refused::There("d".into())));
        assert_eq!(fs::read(dir.join("mods/d/42/x.bin")).unwrap(), b"first");
        // a damaged file: nothing of it stays
        let mut bytes = zip(&[("42/x.bin", 1, b"packed packed packed"), ("42/y.bin", 1, b"stored")]);
        let at = bytes.windows(6).position(|w| w == b"stored").unwrap();
        bytes[at] ^= 1;
        fs::write(dir.join("e.zip"), bytes).unwrap();
        assert!(matches!(add(&dir.join("e.zip"), &dir.join("mods")), Err(Refused::Io(_))));
        assert_eq!(fs::read_dir(dir.join("mods")).unwrap().count(), 1);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn several_mods_are_added_together_or_not_at_all() {
        let dir = folder("together");
        let (new, mods) = (dir.join("new"), dir.join("mods"));
        for name in ["a", "b"] {
            fs::create_dir_all(new.join(name)).unwrap();
        }
        // the third is not there: its move fails
        let names = ["a", "b", "c"].map(String::from);
        assert!(matches!(all_or_none(names.iter(), &new, &mods), Err(Refused::Io(_))));
        assert_eq!(fs::read_dir(&mods).unwrap().count(), 0);
        all_or_none(names[..2].iter(), &new, &mods).unwrap();
        assert_eq!(fs::read_dir(&mods).unwrap().count(), 2);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_mod_is_turned_off_and_on() {
        let dir = folder("turn");
        let mods = dir.join("mods");
        added(&dir, "Música.zip", &[("42/x.bin", 1, b"x")]).unwrap();
        added(&dir, "b.zip", &[("42/x.bin", 1, b"x")]).unwrap();
        turn(&mods, "Música", false).unwrap();
        turn(&mods, "Música", false).unwrap();
        assert_eq!(fs::read_to_string(mods.join(OFF)).unwrap(), "Música\n");
        assert_eq!(list(&mods).iter().map(|m| m.on).collect::<Vec<_>>(), [false, true]);
        turn(&mods, "Música", true).unwrap();
        assert!(list(&mods).iter().all(|m| m.on));
        fs::remove_dir_all(dir).unwrap();
    }
}
