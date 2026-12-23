//! The files of a `.zip`: a save, as a backup tool or another player hands it over, or a mod. Found by the archive's own
//! list, so a large archive costs a few reads, and checked by their sums.
//! doc: docs/dev/reference/saves.md#a-save-from-elsewhere

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::Path;

use flate2::Crc;
use flate2::read::DeflateDecoder;

/// More than any save of the game, and than any list: what is past it is not one (an archive can claim any size).
const MOST: u32 = 64 << 20;
const END: usize = 22;
const ENTRY: usize = 46;
const LOCAL: usize = 30;

/// A file of the archive.
#[derive(Debug, Clone, Copy)]
pub struct Entry {
    /// When it was changed, in the archive's own order: later is larger.
    pub changed: u32,
    stored: bool,
    sum: u32,
    packed: u32,
    pub size: u32,
    at: u32,
}

fn u16_at(b: &[u8], at: usize) -> usize {
    b.get(at..at + 2).map_or(0, |b| usize::from(b[0]) | usize::from(b[1]) << 8)
}

fn u32_at(b: &[u8], at: usize) -> u32 {
    b.get(at..at + 4).map_or(0, |b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

fn part(file: &mut File, at: u64, size: usize) -> io::Result<Vec<u8>> {
    file.seek(SeekFrom::Start(at))?;
    let mut data = vec![0; size];
    file.read_exact(&mut data)?;
    Ok(data)
}

/// The newest file of a save's size `wanted` takes by its path.
pub fn newest(archive: &Path, wanted: impl Fn(&str) -> bool) -> Option<Entry> {
    let mut found: Option<Entry> = None;
    for (name, entry) in list(archive)? {
        let sized = entry.size <= MOST && entry.packed <= MOST;
        if sized && wanted(&name) && found.is_none_or(|f| entry.changed > f.changed) {
            found = Some(entry);
        }
    }
    found
}

/// Every file of the archive this can read that is not empty, by its path; none when it is no archive this reads (split
/// or of the 64-bit kind). Encrypted files are left out.
pub fn list(archive: &Path) -> Option<Vec<(String, Entry)>> {
    let mut file = File::open(archive).ok()?;
    let length = file.metadata().ok()?.len();
    let tail_size = length.min(END as u64 + 0xffff);
    let tail = part(&mut file, length - tail_size, usize::try_from(tail_size).ok()?).ok()?;
    let end = tail.windows(4).rposition(|w| w == b"PK\x05\x06")?;
    let (size, at) = (u32_at(&tail, end + 12), u32_at(&tail, end + 16));
    if size > MOST {
        return None;
    }
    let list = part(&mut file, u64::from(at), usize::try_from(size).ok()?).ok()?;
    let mut rest = &list[..];
    let mut files = Vec::new();
    while rest.len() >= ENTRY && rest.starts_with(b"PK\x01\x02") {
        let name_end = ENTRY + u16_at(rest, 28);
        let name = String::from_utf8_lossy(rest.get(ENTRY..name_end)?).replace('\\', "/");
        let method = u16_at(rest, 10);
        let entry = Entry {
            changed: u32_at(rest, 12),
            stored: method == 0,
            sum: u32_at(rest, 16),
            packed: u32_at(rest, 20),
            size: u32_at(rest, 24),
            at: u32_at(rest, 42),
        };
        let readable = u16_at(rest, 8) & 1 == 0 && (method == 0 || method == 8);
        if readable && entry.size > 0 {
            files.push((name, entry));
        }
        rest = rest.get(name_end + u16_at(rest, 30) + u16_at(rest, 32)..)?;
    }
    Some(files)
}

/// The file's contents, as the archive's sum says they were.
pub fn read(archive: &Path, entry: &Entry) -> io::Result<Vec<u8>> {
    let mut data = Vec::new();
    copy(archive, entry, &mut data)?;
    Ok(data)
}

/// Writes to `out` what the sum of `data` counts, and how much it was.
struct Summed<'a, W: Write> {
    out: &'a mut W,
    sum: Crc,
}

impl<W: Write> Write for Summed<'_, W> {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.out.write_all(data)?;
        self.sum.update(data);
        Ok(data.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        self.out.flush()
    }
}

/// The file's contents to `out`; an error when they are not what the archive's sum says (what is written then is not
/// to be used).
pub fn copy(archive: &Path, entry: &Entry, out: &mut impl Write) -> io::Result<()> {
    let damaged = || io::Error::new(io::ErrorKind::InvalidData, format!("{}: damaged", archive.display()));
    let mut file = File::open(archive)?;
    let head = part(&mut file, u64::from(entry.at), LOCAL)?;
    if !head.starts_with(b"PK\x03\x04") {
        return Err(damaged());
    }
    let skip = i64::try_from(u16_at(&head, 26) + u16_at(&head, 28)).map_err(|_| damaged())?;
    file.seek(SeekFrom::Current(skip))?;
    let packed = file.take(u64::from(entry.packed));
    let mut to = Summed { out, sum: Crc::new() };
    let most = u64::from(entry.size) + 1; // one more than it says: a file that goes on is damaged
    let copied = if entry.stored {
        io::copy(&mut packed.take(most), &mut to)?
    } else {
        io::copy(&mut DeflateDecoder::new(packed).take(most), &mut to)?
    };
    if copied != u64::from(entry.size) || to.sum.sum() != entry.sum {
        return Err(damaged());
    }
    Ok(())
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use flate2::Compression;
    use flate2::write::DeflateEncoder;
    use std::io::Write;

    /// An archive of (path, time, data); every second file is packed, the others stored.
    pub fn zip(files: &[(&str, u32, &[u8])]) -> Vec<u8> {
        let (mut out, mut list) = (Vec::new(), Vec::new());
        for (i, (name, changed, data)) in files.iter().enumerate() {
            let (method, packed) = if i % 2 == 0 {
                let mut e = DeflateEncoder::new(Vec::new(), Compression::default());
                e.write_all(data).unwrap();
                (8u16, e.finish().unwrap())
            } else {
                (0, data.to_vec())
            };
            let mut sum = Crc::new();
            sum.update(data);
            let mut common = Vec::new();
            common.extend(20u16.to_le_bytes());
            common.extend(0u16.to_le_bytes());
            common.extend(method.to_le_bytes());
            common.extend(changed.to_le_bytes());
            for v in [sum.sum(), packed.len() as u32, data.len() as u32] {
                common.extend(v.to_le_bytes());
            }
            common.extend((name.len() as u16).to_le_bytes());
            common.extend(0u16.to_le_bytes());
            list.extend(b"PK\x01\x02\x14\x00");
            list.extend(&common);
            list.extend([0; 10]);
            list.extend((out.len() as u32).to_le_bytes());
            list.extend(name.as_bytes());
            out.extend(b"PK\x03\x04");
            out.extend(&common);
            out.extend(name.as_bytes());
            out.extend(packed);
        }
        let at = out.len() as u32;
        out.extend(&list);
        out.extend(b"PK\x05\x06\0\0\0\0");
        out.extend((files.len() as u16).to_le_bytes());
        out.extend((files.len() as u16).to_le_bytes());
        out.extend((list.len() as u32).to_le_bytes());
        out.extend(at.to_le_bytes());
        out.extend(3u16.to_le_bytes());
        out.extend(b"hey");
        out
    }

    #[test]
    fn a_damaged_archive_is_refused_and_any_other_file_has_no_save() {
        let file = std::env::temp_dir().join(format!("mtf-zip-{}.zip", std::process::id()));
        let good = zip(&[("a/save.dat", 5, b"packed packed packed"), ("b/save.dat", 9, b"stored")]);
        std::fs::write(&file, &good).unwrap();
        let wanted = |n: &str| n.ends_with("save.dat");
        let e = newest(&file, wanted).unwrap();
        assert_eq!(read(&file, &e).unwrap(), b"stored");
        let e = newest(&file, |n| n.starts_with("a/")).unwrap();
        assert_eq!(read(&file, &e).unwrap(), b"packed packed packed");
        // any one byte changed or the end cut: never other contents than the file's, never a crash
        for i in 0..good.len() {
            let mut bad = good.clone();
            bad[i] ^= 0x41;
            std::fs::write(&file, &bad).unwrap();
            if let Some(Ok(data)) = newest(&file, wanted).map(|e| read(&file, &e)) {
                assert!(data == b"stored" || data == b"packed packed packed", "byte {i}");
            }
            std::fs::write(&file, &good[..i]).unwrap();
            assert!(newest(&file, wanted).is_none_or(|e| read(&file, &e).is_ok_and(|d| d == b"stored")));
        }
        std::fs::remove_file(&file).unwrap();
    }
}
