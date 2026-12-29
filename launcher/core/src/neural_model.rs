//! NVIDIA's DLSS 5 model, a file the player has: put where the game looks for it, in `vendor-libs` beside its program.
//! The game never comes with it nor downloads it, and NVIDIA's own runtime checks its signature when it loads it.
//! doc: docs/dev/reference/neural-rendering.md#adding-the-file

use std::fs::{self, File};
use std::io::{self, Read};
use std::path::Path;

pub const FILE: &str = "nvngx_dlssnr.dll";
/// Where it is copied until it is whole.
const NEW: &str = ".nvngx_dlssnr.new";
/// The community's converted (FP16) file, which NVIDIA's runtime refuses: its size.
const CONVERTED: u64 = 276_162_560;
/// The headers of a program are within its first bytes.
const HEAD: u64 = 4096;

/// Why a file was not added.
#[derive(Debug, PartialEq, Eq)]
pub enum Refused {
    /// Another file, or one cut short.
    NotIt,
    /// The model, but not as NVIDIA signed it.
    Changed,
    Io(String),
}

impl From<io::Error> for Refused {
    fn from(e: io::Error) -> Refused {
        Refused::Io(e.to_string())
    }
}

pub fn installed(dir: &Path) -> bool {
    dir.join(FILE).is_file()
}

fn number(head: &[u8], at: usize, bytes: usize) -> Option<u64> {
    let bytes = head.get(at..at.checked_add(bytes)?)?;
    Some(bytes.iter().rev().fold(0, |n, b| n << 8 | u64::from(*b)))
}

/// Where a 64-bit Windows library of `size` bytes says its signature ends (0: it has none); none: it is no such library.
fn signature_end(head: &[u8], size: u64) -> Option<u64> {
    let pe = usize::try_from(number(head, 0x3C, 4)?).ok()?;
    let optional = pe.checked_add(24)?;
    let library = head.starts_with(b"MZ")
        && number(head, pe, 4)? == 0x4550
        && number(head, pe + 4, 2)? == 0x8664
        && number(head, pe + 22, 2)? & 0x2000 != 0
        && number(head, optional, 2)? == 0x20B;
    let (at, length) = (number(head, optional + 144, 4)?, number(head, optional + 148, 4)?);
    let end = if length == 0 { 0 } else { at + length };
    (library && end <= size).then_some(end)
}

fn check(file: &Path) -> Result<(), Refused> {
    let name = file.file_name().unwrap_or_default().to_string_lossy().to_lowercase();
    if !name.starts_with("nvngx_dlssnr") {
        return Err(Refused::NotIt);
    }
    let mut head = vec![];
    let opened = File::open(file)?;
    let size = opened.metadata()?.len();
    opened.take(HEAD).read_to_end(&mut head)?;
    match signature_end(&head, size) {
        None => Err(Refused::NotIt),
        Some(end) if end == 0 || size == CONVERTED => Err(Refused::Changed),
        Some(_) => Ok(()),
    }
}

/// Copies the player's `file` into `dir` under the name the game looks for; one that is there is replaced whole.
pub fn add(file: &Path, dir: &Path) -> Result<(), Refused> {
    check(file)?;
    fs::create_dir_all(dir)?;
    let to = dir.join(FILE);
    if to.exists() && to.canonicalize()? == file.canonicalize()? {
        return Ok(());
    }
    let new = dir.join(NEW);
    let done = fs::copy(file, &new).and_then(|_| fs::rename(&new, &to));
    if done.is_err() {
        let _ = fs::remove_file(&new);
    }
    Ok(done?)
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    /// A made-up library: its headers, and a signature of `signed` bytes at its end.
    pub(crate) fn library(signed: u32) -> Vec<u8> {
        let mut file = vec![0; 1024];
        let mut put = |at: usize, bytes: &[u8]| file[at..at + bytes.len()].copy_from_slice(bytes);
        put(0, b"MZ");
        put(0x3C, &[0x80]);
        put(0x80, b"PE\0\0\x64\x86");
        put(0x96, &[0x22, 0x20]);
        put(0x98, &[0x0B, 0x02]);
        put(0x98 + 144, &1024u32.to_le_bytes());
        put(0x98 + 148, &signed.to_le_bytes());
        file.resize(1024 + signed as usize, 7);
        file
    }

    #[test]
    fn only_nvidias_whole_file_is_added() {
        let root = std::env::temp_dir().join(format!("mtf-model-{}", std::process::id()));
        let (from, to) = (root.join("Downloads"), root.join("vendor-libs"));
        fs::create_dir_all(&from).unwrap();
        let mut other_machine = library(64);
        other_machine[0x84] = 0x4C;
        let cut = library(64)[..1050].to_vec();
        for (name, bytes, said) in [
            ("nvngx_dlss.dll", library(64), Refused::NotIt),
            (FILE, b"<html>".to_vec(), Refused::NotIt),
            (FILE, other_machine, Refused::NotIt),
            (FILE, cut, Refused::NotIt),
            (FILE, library(0), Refused::Changed),
        ] {
            fs::write(from.join(name), bytes).unwrap();
            assert_eq!(add(&from.join(name), &to), Err(said));
        }
        assert!(matches!(add(&from.join("nvngx_dlssnr_none.dll"), &to), Err(Refused::Io(_))));
        assert!(!installed(&to) && !to.exists(), "a refused file leaves nothing");

        let good = from.join("nvngx_dlssnr (1).dll");
        for signed in [64, 80] {
            fs::write(&good, library(signed)).unwrap();
            assert_eq!(add(&good, &to), Ok(()));
            assert_eq!(fs::read(to.join(FILE)).unwrap(), library(signed), "a newer one takes its place");
        }
        assert_eq!(add(&to.join(FILE), &to), Ok(()), "the one in use, picked again, stays");
        assert_eq!(fs::read(to.join(FILE)).unwrap(), library(80));
        assert_eq!(fs::read_dir(&to).unwrap().count(), 1);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn the_file_has_the_runtimes_name() {
        let source = fs::read_to_string(crate::repo_file("runtime/gfx/vk/vk_neural.c")).unwrap();
        assert!(source.contains(&format!("#define FILE_NAME \"{FILE}\"")));
    }
}
