//! Install the package's redistributable runtime files, preserving player-owned folders.
//! doc: docs/dev/reference/setup-program.md#package-layout

use crate::engine::Failure;
use mtf_launcher_core::install::INSTALL_MARKER;
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    path::Path,
    sync::atomic::{AtomicBool, Ordering},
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

pub fn install(root: &Path, dest: &Path, stop: &AtomicBool) -> Result<(), Failure> {
    copying(stop)?;
    let marker = dest.join(INSTALL_MARKER);
    let same = root.canonicalize()? == dest.canonicalize()?;
    if !same && !marker.is_file() {
        for entry in fs::read_dir(dest)? {
            if entry?.file_name() != LOCK {
                return Err(Failure::new("nonempty", dest.display(), 111));
            }
        }
    }
    let mut files = vec![LAUNCHER, "kit", "fonts", "brand", "pipeline-states.txt"];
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
    if !same {
        // A destination inside one of the payload's own folders is refused before anything is written to it.
        let into = dest.canonicalize()?;
        for name in &files {
            if into.starts_with(root.join(name).canonicalize()?) {
                return Err(Failure::new("nonempty", dest.display(), 111));
            }
        }
    }
    if !marker.is_file() {
        File::create_new(&marker)?;
    }
    if !same {
        for name in files {
            copy(&root.join(name), &dest.join(name), stop)?;
        }
    }
    Ok(())
}
