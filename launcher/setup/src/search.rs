//! Looks for the player's copy of the game in the places copies are kept: the download, desktop and document
//! folders, beside setup, and the top of each drive. Names only decide what is tried: the runner checks the copy.
//! doc: docs/dev/reference/setup-program.md#finding-the-copy
use std::{
    collections::BTreeSet,
    env, fs,
    path::{Path, PathBuf},
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    thread,
    time::{Duration, Instant},
};

/// Folders below a root that are looked into.
const DEPTH: usize = 2;
/// A sleeping disk or a network drive that is gone must not hold the window: what is found by then is used.
const TIME: Duration = Duration::from_secs(4);
/// The game's title, as a copy's name may spell it, and its title id.
const TITLE: &str = "mariotennisfever";
const TITLE_ID: &str = "0400d4201c6ea000";

fn named(name: &str) -> bool {
    let plain: String = name.to_lowercase().chars().filter(|c| c.is_alphanumeric()).collect();
    plain.contains(TITLE) || plain.contains(TITLE_ID)
}

fn is_dump(dir: &Path) -> bool {
    dir.join("exefs").is_dir() && dir.join("romfs").exists()
}

/// The copies in `dir` and the folders below it, links not followed.
fn walk(dir: &Path, depth: usize, inside: bool, stop: &AtomicBool, found: &mut Vec<PathBuf>) {
    let Ok(entries) = fs::read_dir(dir) else { return };
    for entry in entries.flatten() {
        if stop.load(Ordering::Acquire) {
            return;
        }
        let Ok(kind) = entry.file_type() else { continue };
        let (path, name) = (entry.path(), entry.file_name().to_string_lossy().into_owned());
        let ours = inside || named(&name);
        if kind.is_file() {
            if ours && path.extension().is_some_and(|e| e.eq_ignore_ascii_case("nup")) {
                found.push(path);
            }
        } else if kind.is_dir() && ours && is_dump(&path) {
            found.push(path);
        } else if kind.is_dir() && depth > 0 && !name.starts_with(['.', '$']) {
            walk(&path, depth - 1, ours, stop, found);
        }
    }
}

/// Where to look: the depth is smaller at the top of a drive, whose folders are many.
fn roots(package: &Path) -> Vec<(PathBuf, usize)> {
    let mut roots = vec![(package.into(), DEPTH)];
    roots.extend(package.parent().map(|p| (p.into(), 1)));
    if let Some(home) = env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(PathBuf::from) {
        roots.extend(["Downloads", "Desktop", "Documents", "Games"].map(|d| (home.join(d), DEPTH)));
    }
    if cfg!(windows) {
        roots.extend(('C'..='Z').map(|letter| (PathBuf::from(format!("{letter}:\\")), 1)));
    } else {
        roots.extend(["/mnt", "/media", "/run/media"].map(|d| (d.into(), DEPTH)));
    }
    roots
}

/// The likely copies, the best first: a single file before a folder, the version this release needs before others.
pub fn copies(package: &Path, stop: &AtomicBool) -> Vec<PathBuf> {
    look(roots(package), stop)
}

fn look(roots: Vec<(PathBuf, usize)>, stop: &AtomicBool) -> Vec<PathBuf> {
    let (tx, rx) = mpsc::channel();
    let ended = Arc::new(AtomicBool::new(false));
    for (root, depth) in roots {
        let (tx, ended) = (tx.clone(), ended.clone());
        // not joined: one that waits for a drive ends by itself and has nothing left to say
        thread::spawn(move || {
            let mut found = vec![];
            walk(&root, depth, false, &ended, &mut found);
            let _ = tx.send(found);
        });
    }
    drop(tx);
    let (start, mut found) = (Instant::now(), BTreeSet::new());
    while start.elapsed() < TIME && !stop.load(Ordering::Acquire) {
        match rx.recv_timeout(Duration::from_millis(50)) {
            Ok(some) => found.extend(some),
            Err(mpsc::RecvTimeoutError::Timeout) => (),
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        }
    }
    ended.store(true, Ordering::Release);
    let mut found: Vec<_> = found.into_iter().collect();
    found.sort_by_key(|p| (!p.to_string_lossy().contains("1.1.1"), p.is_dir()));
    found
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn copies_are_found_by_name_the_best_first() {
        let root = env::temp_dir().join(format!("mtf-search-{}", std::process::id()));
        for dir in
            ["Mario Tennis Fever dump/exefs", "Mario Tennis Fever dump/romfs", "other/exefs", "other/romfs", "a/b/c"]
        {
            fs::create_dir_all(root.join(dir)).unwrap();
        }
        let new = root.join("a/MARIO_TENNIS-Fever [0400D4201C6EA000] 1.1.1.NUP");
        let deep = root.join("a/b/Mario Tennis Fever.nup");
        let far = root.join("a/b/c/Mario Tennis Fever.nup");
        for file in [&new, &deep, &far, &root.join("Another Game.nup"), &root.join("Mario Tennis Fever.txt")] {
            fs::write(file, "").unwrap();
        }
        let found = look(vec![(root.clone(), DEPTH), (root.join("missing"), DEPTH)], &AtomicBool::new(false));
        assert_eq!(found, [new, deep, root.join("Mario Tennis Fever dump")]);
        assert!(look(vec![(root.clone(), DEPTH)], &AtomicBool::new(true)).is_empty());
        fs::remove_dir_all(root).unwrap();
    }
}
