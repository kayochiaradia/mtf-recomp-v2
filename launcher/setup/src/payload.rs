//! Install the package's redistributable runtime files, preserving player-owned folders.
//! doc: docs/dev/reference/setup-program.md#package-layout

use crate::engine::Failure;
use mtf_launcher_core::install::INSTALL_MARKER;
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    path::{Path, PathBuf},
    sync::atomic::{AtomicBool, Ordering},
};

pub const LAUNCHER: &str = if cfg!(windows) { "MTF Recomp.exe" } else { "mtf-launcher" };
const LOCK: &str = ".mtf-setup.lock";
/// Where the package keeps the launcher: at its top it would look like an installed game beside the setup program.
const FILES: &str = "files";

/// A destination held for one setup. Let go of, it takes back what holding it made: the lock and the folders, unless an
/// installation is there now (its lock stays) or someone put something in them.
#[derive(Debug)]
pub struct Claim {
    lock: PathBuf,
    /// The folders that were not there before, the deepest first.
    made: Vec<PathBuf>,
    _held: File,
}

impl Drop for Claim {
    fn drop(&mut self) {
        let installed = self.lock.with_file_name(INSTALL_MARKER).is_file();
        // removed while it is held, so nobody can hold a lock that is about to go
        if !installed && fs::remove_file(&self.lock).is_ok() {
            let _ = self.made.iter().try_for_each(fs::remove_dir);
        }
    }
}

pub fn claim(dest: &Path) -> Result<Claim, Failure> {
    let made = dest.ancestors().take_while(|d| !d.as_os_str().is_empty() && !d.exists()).map(PathBuf::from).collect();
    fs::create_dir_all(dest)?;
    let mut options = OpenOptions::new();
    options.create(true).truncate(false).read(true).write(true);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        const FILE_ATTRIBUTE_HIDDEN: u32 = 2;
        options.attributes(FILE_ATTRIBUTE_HIDDEN); // on Linux the dot hides it
    }
    let lock = dest.join(LOCK);
    let f = options.open(&lock)?;
    match f.try_lock() {
        Ok(()) => Ok(Claim { lock, made, _held: f }),
        Err(fs::TryLockError::WouldBlock) => Err(Failure::new("in-use", dest.display(), 123)),
        Err(fs::TryLockError::Error(e)) => Err(e.into()),
    }
}

fn copying(stop: &AtomicBool) -> Result<(), Failure> {
    if stop.load(Ordering::Acquire) { Err(Failure::new("cancelled", "", 124)) } else { Ok(()) }
}

fn copy(src: &Path, dst: &Path, stop: &AtomicBool) -> Result<(), Failure> {
    copying(stop)?;
    let meta = src.symlink_metadata()?;
    if meta.is_symlink() || dst.symlink_metadata().is_ok_and(|m| m.is_symlink()) {
        return Err(io::Error::other(src.display().to_string()).into());
    }
    if meta.is_dir() {
        fs::create_dir_all(dst)?;
        for e in fs::read_dir(src)? {
            let e = e?;
            copy(&e.path(), &dst.join(e.file_name()), stop)?;
        }
    } else if meta.is_file() {
        copy_file(src, dst, meta.permissions(), stop)?;
    } else {
        return Err(io::Error::other(src.display().to_string()).into());
    }
    Ok(())
}

fn copy_file(src: &Path, dst: &Path, permissions: fs::Permissions, stop: &AtomicBool) -> Result<(), Failure> {
    let mut source = File::open(src)?;
    let mut block = [0u8; 64 * 1024];
    // A previous extraction may have lost the owner's execute bit even with identical bytes.
    #[cfg(unix)]
    let needs_exec = {
        use std::os::unix::fs::PermissionsExt;
        permissions.mode() & 0o100 != 0 && dst.is_file() && fs::metadata(dst)?.permissions().mode() & 0o100 == 0
    };
    #[cfg(not(unix))]
    let needs_exec = false;
    if !needs_exec && dst.is_file() && fs::metadata(dst)?.len() == source.metadata()?.len() {
        let mut prior = File::open(dst)?;
        let mut previous = [0u8; 64 * 1024];
        loop {
            copying(stop)?;
            let n = source.read(&mut block)?;
            if n == 0 {
                return Ok(());
            }
            prior.read_exact(&mut previous[..n])?;
            if previous[..n] != block[..n] {
                break;
            }
        }
        use std::io::Seek;
        source.rewind()?;
    }
    let temp = dst.with_file_name(format!(".mtf-copy-{}", std::process::id()));
    let mut file = File::create_new(&temp)?;
    let result = (|| -> Result<(), Failure> {
        loop {
            copying(stop)?;
            let n = source.read(&mut block)?;
            if n == 0 {
                break;
            }
            file.write_all(&block[..n])?;
        }
        file.sync_all()?;
        drop(file);
        fs::set_permissions(&temp, permissions)?;
        fs::rename(&temp, dst)?;
        Ok(())
    })();
    if result.is_err() {
        fs::remove_file(&temp)?;
    }
    result?;
    Ok(())
}

/// Refuses a folder with someone else's files: a destination is new, empty (but for the lock) or an installation.
pub fn check(dest: &Path) -> Result<(), Failure> {
    if dest.is_dir() && !dest.join(INSTALL_MARKER).is_file() {
        for entry in fs::read_dir(dest)? {
            if entry?.file_name() != LOCK {
                return Err(Failure::new("nonempty", dest.display(), 111));
            }
        }
    }
    Ok(())
}

/// A payload file's place in the package; a checkout's build folder has the launcher at its top.
fn source(root: &Path, name: &str) -> PathBuf {
    let kept = root.join(FILES).join(name);
    if name == LAUNCHER && kept.is_file() { kept } else { root.join(name) }
}

/// Copies the payload. `dest` may be the package itself: a RecompLauncher prepares the game where it unpacked it.
pub fn install(root: &Path, dest: &Path, stop: &AtomicBool) -> Result<(), Failure> {
    copying(stop)?;
    let marker = dest.join(INSTALL_MARKER);
    let same = root.canonicalize()? == dest.canonicalize()?;
    if !same {
        check(dest)?;
    }
    let mut files = vec![LAUNCHER, "kit", "fonts", "brand", "pipeline-states.txt"];
    if cfg!(windows) {
        files.push("SDL3.dll");
    }
    // The licence texts go along: the package may be deleted afterwards, the libraries they belong to stay.
    let notices = ["LICENSE", "THIRD_PARTY_NOTICES.md", "licences"];
    for name in ["libusb-1.0.dll", "libusb-1.0.LICENSE.txt", "renhdrum.dll"].into_iter().chain(notices) {
        if root.join(name).exists() {
            files.push(name);
        }
    }
    for name in &files {
        if !source(root, name).exists() {
            return Err(Failure::new("tool-missing", root.join(name).display(), 111));
        }
    }
    if !same {
        // A destination inside one of the payload's own folders is refused before anything is written to it.
        let into = dest.canonicalize()?;
        for name in &files {
            if into.starts_with(source(root, name).canonicalize()?) {
                return Err(Failure::new("nonempty", dest.display(), 111));
            }
        }
    }
    if !marker.is_file() {
        File::create_new(&marker)?;
    }
    for name in files {
        let from = source(root, name);
        if !same || from != root.join(name) {
            copy(&from, &dest.join(name), stop)?;
        }
    }
    Ok(())
}
