//! Install the package's redistributable runtime files, preserving player-owned folders.
//! doc: docs/dev/reference/setup-program.md#package-layout

use crate::engine::Failure;
use mtf_launcher_core::install::INSTALL_MARKER;
use std::{
    fs::{self, File, OpenOptions},
    io,
    path::Path,
};

pub const LAUNCHER: &str = if cfg!(windows) { "MTF Recomp.exe" } else { "mtf-launcher" };
const LOCK: &str = ".mtf-setup.lock";

pub fn claim(dest: &Path) -> Result<File, Failure> {
    fs::create_dir_all(dest)?;
    let f = OpenOptions::new().create(true).truncate(false).read(true).write(true).open(dest.join(LOCK))?;
    match f.try_lock() {
        Ok(()) => Ok(f),
        Err(fs::TryLockError::WouldBlock) => Err(Failure::new("in-use", dest.display(), 123)),
        Err(fs::TryLockError::Error(e)) => Err(e.into()),
    }
}

fn copy(src: &Path, dst: &Path) -> io::Result<()> {
    let meta = src.symlink_metadata()?;
    if meta.is_symlink() || dst.symlink_metadata().is_ok_and(|m| m.is_symlink()) {
        return Err(io::Error::other(src.display().to_string()));
    }
    if meta.is_dir() {
        fs::create_dir_all(dst)?;
        for e in fs::read_dir(src)? {
            let e = e?;
            copy(&e.path(), &dst.join(e.file_name()))?;
        }
    } else if meta.is_file() {
        let temp = dst.with_file_name(format!(".mtf-copy-{}", std::process::id()));
        let mut file = File::create_new(&temp)?;
        let result = (|| {
            io::copy(&mut File::open(src)?, &mut file)?;
            file.sync_all()?;
            drop(file);
            fs::set_permissions(&temp, meta.permissions())?;
            fs::rename(&temp, dst)
        })();
        if result.is_err() {
            fs::remove_file(&temp)?;
        }
        result?;
    } else {
        return Err(io::Error::other(src.display().to_string()));
    }
    Ok(())
}

pub fn install(root: &Path, dest: &Path) -> Result<(), Failure> {
    let marker = dest.join(INSTALL_MARKER);
    let same = root.canonicalize()? == dest.canonicalize()?;
    if !same && !marker.is_file() {
        for entry in fs::read_dir(dest)? {
            if entry?.file_name() != LOCK {
                return Err(Failure::new("nonempty", dest.display(), 111));
            }
        }
    }
    let mut files = vec![LAUNCHER, "kit", "fonts", "pipeline-states.txt"];
    if cfg!(windows) {
        files.push("SDL3.dll");
    }
    for name in ["libusb-1.0.dll", "libusb-1.0.LICENSE.txt", "renhdrum.dll"] {
        if root.join(name).is_file() {
            files.push(name);
        }
    }
    for name in &files {
        if !root.join(name).exists() {
            return Err(Failure::new("tool-missing", root.join(name).display(), 111));
        }
    }
    if !marker.is_file() {
        File::create_new(&marker)?;
    }
    if !same {
        for name in files {
            let src = root.join(name);
            if dest.canonicalize()?.starts_with(src.canonicalize()?) {
                return Err(Failure::new("nonempty", dest.display(), 111));
            }
            copy(&src, &dest.join(name))?;
        }
    }
    Ok(())
}
