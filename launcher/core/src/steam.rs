//! The launcher among Steam's non-Steam games, for Big Picture and the Steam Deck: an entry in each user's
//! `config/shortcuts.vdf`, as Steam's own "Add a Non-Steam Game" writes it, and the pictures of the library.
//! doc: docs/dev/reference/launcher.md#add-to-steam

use std::path::{Path, PathBuf};
use std::{fs, io};

use flate2::Crc;

use crate::install::path_key;

/// Steam on this PC, as the platform finds it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Steam {
    pub dir: PathBuf,
    /// It writes its own list over the file while it runs.
    pub running: bool,
}

pub struct Shortcut {
    pub name: String,
    pub program: PathBuf,
    pub icon: PathBuf,
    /// The program's options for a new entry; the player's own stay in one that is there.
    pub options: &'static str,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Refused {
    /// No Steam here, or nobody has signed in to it.
    Absent,
    Running,
    Io(String),
}

/// The library's pictures: what follows the entry's number in the file's name, and the size Steam asks for.
pub const PICTURES: [(&str, (usize, usize)); 3] =
    [("p.png", (600, 900)), (".png", (920, 430)), ("_hero.png", (1920, 620))];

/// Writes a picture of a size to a path.
pub type Draw<'a> = dyn FnMut((usize, usize), &Path) -> Result<(), String> + 'a;

const FILE: &str = "shortcuts.vdf";
/// Deeper than any list Steam writes (the file, the list, an entry, its tags): a damaged file ends here.
const DEPTH: u32 = 16;

/// Steam's binary key-values: a kind byte, a name ended by NUL, a value; 8 ends a map. Texts stay the bytes they are.
#[derive(Clone, Debug, PartialEq, Eq)]
enum Value {
    Map(Map),
    Text(Vec<u8>),
    Int([u8; 4]),
    Long([u8; 8]),
}
type Map = Vec<(Vec<u8>, Value)>;

/// Adds the shortcut for every user of this Steam, or updates the one that is there. `draw` writes a picture of a
/// size to a path; one that is there, the player's own maybe, is kept.
pub fn add(steam: Option<&Steam>, shortcut: &Shortcut, draw: &mut Draw) -> Result<(), Refused> {
    let steam = steam.ok_or(Refused::Absent)?;
    let users = users(&steam.dir);
    if users.is_empty() {
        return Err(Refused::Absent);
    }
    if steam.running {
        return Err(Refused::Running);
    }
    let mut result = Ok(());
    for config in users {
        let one = add_for(&config, shortcut).and_then(|id| pictures(&config.join("grid"), id, draw));
        result = result.and(one.map_err(Refused::Io));
    }
    result
}

/// The settings folder of each user who signed in here (`userdata/0` is nobody's).
fn users(steam: &Path) -> Vec<PathBuf> {
    let Ok(dir) = fs::read_dir(steam.join("userdata")) else { return vec![] };
    let mut users: Vec<_> = dir
        .flatten()
        .filter(|e| e.file_name().to_str().is_some_and(|n| n != "0" && n.bytes().all(|b| b.is_ascii_digit())))
        .map(|e| e.path())
        .filter(|p| p.is_dir())
        .map(|p| p.join("config"))
        .collect();
    users.sort();
    users
}

/// Writes the entry into one user's list, and returns its number.
fn add_for(config: &Path, shortcut: &Shortcut) -> Result<u32, String> {
    let path = config.join(FILE);
    let before = match fs::read(&path) {
        Ok(bytes) => bytes,
        Err(e) if e.kind() == io::ErrorKind::NotFound => vec![],
        Err(e) => return Err(e.to_string()),
    };
    let (after, id) = with(&before, shortcut).ok_or_else(|| format!("{}: ?", path.display()))?;
    if after != before {
        let save = || -> io::Result<()> {
            fs::create_dir_all(config)?;
            if !before.is_empty() {
                fs::write(config.join(format!("{FILE}.bak")), &before)?;
            }
            let part = config.join(format!("{FILE}.part"));
            fs::write(&part, &after).and_then(|()| fs::rename(&part, &path)).inspect_err(|_| {
                let _ = fs::remove_file(&part);
            })
        };
        save().map_err(|e| e.to_string())?;
    }
    Ok(id)
}

fn pictures(grid: &Path, id: u32, draw: &mut Draw) -> Result<(), String> {
    fs::create_dir_all(grid).map_err(|e| e.to_string())?;
    for (suffix, size) in PICTURES {
        let path = grid.join(format!("{id}{suffix}"));
        if !path.exists() {
            draw(size, &path)?;
        }
    }
    Ok(())
}

/// The list with the shortcut in it, and the entry's number; none: not a list this understands, which is left alone.
fn with(file: &[u8], shortcut: &Shortcut) -> Option<(Vec<u8>, u32)> {
    let mut root = if file.is_empty() { vec![] } else { read(file)? };
    if !root.iter().any(|(k, _)| k.eq_ignore_ascii_case(b"shortcuts")) {
        root.push((b"shortcuts".into(), Value::Map(vec![])));
    }
    let (_, Value::Map(list)) = root.iter_mut().find(|(k, _)| k.eq_ignore_ascii_case(b"shortcuts"))? else {
        return None;
    };
    if list.iter().any(|(_, v)| !matches!(v, Value::Map(_))) {
        return None;
    }
    let maps =
        || list.iter().enumerate().filter_map(|(i, (_, v))| if let Value::Map(m) = v { Some((i, m)) } else { None });
    let same = maps().find(|(_, m)| program(m).is_some_and(|p| path_key(&p) == path_key(&shortcut.program)));
    // an installation that was moved: its entry leads to a program that is gone
    let moved = || {
        maps().find(|(_, m)| {
            text(m, b"AppName") == Some(shortcut.name.as_bytes()) && program(m).is_some_and(|p| !p.exists())
        })
    };
    let at = same.or_else(moved).map(|(i, _)| i);
    let id = match at {
        Some(at) => {
            let Value::Map(entry) = &mut list[at].1 else { return None };
            point(entry, shortcut);
            match get(entry, b"appid") {
                Some(Value::Int(id)) if *id != [0; 4] => u32::from_le_bytes(*id),
                _ => {
                    let id = number(shortcut);
                    set(entry, b"appid", Value::Int(id.to_le_bytes()));
                    id
                }
            }
        }
        None => {
            let id = number(shortcut);
            let key = (0..).map(|n: usize| n.to_string().into_bytes()).find(|n| !list.iter().any(|(k, _)| k == n))?;
            list.push((key, Value::Map(entry(shortcut, id))));
            id
        }
    };
    let mut out = vec![];
    write(&root, &mut out);
    Some((out, id))
}

fn quoted(path: &Path) -> Vec<u8> {
    format!("\"{}\"", path.display()).into_bytes()
}

/// The number Steam gives a shortcut: the CRC-32 of its program and name, the top bit set.
fn number(s: &Shortcut) -> u32 {
    let mut sum = Crc::new();
    sum.update(&quoted(&s.program));
    sum.update(s.name.as_bytes());
    sum.sum() | 0x8000_0000
}

fn entry(s: &Shortcut, id: u32) -> Map {
    let mut m: Map = vec![];
    let int = |n: u32| Value::Int(n.to_le_bytes());
    set(&mut m, b"appid", int(id));
    set(&mut m, b"AppName", Value::Text(s.name.clone().into_bytes()));
    point(&mut m, s);
    set(&mut m, b"ShortcutPath", Value::Text(vec![]));
    set(&mut m, b"LaunchOptions", Value::Text(s.options.into()));
    for (key, n) in [("IsHidden", 0), ("AllowDesktopConfig", 1), ("AllowOverlay", 1), ("OpenVR", 0), ("Devkit", 0)] {
        set(&mut m, key.as_bytes(), int(n));
    }
    set(&mut m, b"DevkitGameID", Value::Text(vec![]));
    set(&mut m, b"DevkitOverrideAppID", int(0));
    set(&mut m, b"LastPlayTime", int(0));
    set(&mut m, b"FlatpakAppID", Value::Text(vec![]));
    set(&mut m, b"tags", Value::Map(vec![]));
    m
}

/// Points an entry at the shortcut's program; the rest of it is the player's.
fn point(m: &mut Map, s: &Shortcut) {
    set(m, b"Exe", Value::Text(quoted(&s.program)));
    set(m, b"StartDir", Value::Text(quoted(s.program.parent().unwrap_or(Path::new("")))));
    set(m, b"icon", Value::Text(s.icon.display().to_string().into_bytes()));
}

// Steam itself has written the same names in other capitals (AppName, appname).
fn get<'a>(m: &'a Map, key: &[u8]) -> Option<&'a Value> {
    m.iter().find(|(k, _)| k.eq_ignore_ascii_case(key)).map(|(_, v)| v)
}

fn set(m: &mut Map, key: &[u8], value: Value) {
    match m.iter_mut().find(|(k, _)| k.eq_ignore_ascii_case(key)) {
        Some((_, v)) => *v = value,
        None => m.push((key.into(), value)),
    }
}

fn text<'a>(m: &'a Map, key: &[u8]) -> Option<&'a [u8]> {
    if let Some(Value::Text(t)) = get(m, key) { Some(t) } else { None }
}

fn program(m: &Map) -> Option<PathBuf> {
    let exe = String::from_utf8_lossy(text(m, b"Exe")?);
    Some(PathBuf::from(exe.trim_matches('"')))
}

fn read(file: &[u8]) -> Option<Map> {
    let mut rest = file;
    let map = read_map(&mut rest, DEPTH)?;
    rest.is_empty().then_some(map)
}

fn read_map(rest: &mut &[u8], depth: u32) -> Option<Map> {
    let mut map = vec![];
    loop {
        let kind = *rest.split_off_first()?;
        if kind == 8 {
            return Some(map);
        }
        let name = read_text(rest)?;
        let value = match kind {
            0 => Value::Map(read_map(rest, depth.checked_sub(1)?)?),
            1 => Value::Text(read_text(rest)?),
            2 => Value::Int(rest.split_off(..4)?.try_into().ok()?),
            7 => Value::Long(rest.split_off(..8)?.try_into().ok()?),
            _ => return None,
        };
        map.push((name, value));
    }
}

fn read_text(rest: &mut &[u8]) -> Option<Vec<u8>> {
    let end = rest.iter().position(|&b| b == 0)?;
    let text = rest.split_off(..end)?.to_vec();
    rest.split_off_first()?;
    Some(text)
}

fn write(map: &Map, out: &mut Vec<u8>) {
    for (name, value) in map {
        let (kind, bytes) = match value {
            Value::Map(_) => (0, vec![]),
            Value::Text(t) => (1, [t, &b"\0"[..]].concat()),
            Value::Int(n) => (2, n.to_vec()),
            Value::Long(n) => (7, n.to_vec()),
        };
        out.push(kind);
        out.extend_from_slice(name);
        out.push(0);
        out.extend(bytes);
        if let Value::Map(m) = value {
            write(m, out);
        }
    }
    out.push(8);
}

#[cfg(test)]
mod tests {
    use super::*;

    const NUMBER: u32 = 0xab1587ea;
    fn shortcut(program: &Path) -> Shortcut {
        Shortcut { name: "MTF Recomp".into(), program: program.into(), icon: "i.png".into(), options: "--play" }
    }
    fn entries(file: &[u8]) -> Vec<Map> {
        let root = read(file).unwrap();
        let Value::Map(list) = &root[0].1 else { panic!() };
        list.iter().map(|(_, v)| if let Value::Map(m) = v { m.clone() } else { panic!() }).collect()
    }

    #[test]
    fn the_first_entry_is_the_bytes_steam_reads() {
        let (file, id) = with(b"", &shortcut(Path::new("/g/m"))).unwrap();
        let mut start = b"\0shortcuts\0\x000\0\x02appid\0".to_vec();
        start.extend(id.to_le_bytes());
        start.extend(b"\x01AppName\0MTF Recomp\0\x01Exe\0\"/g/m\"\0\x01StartDir\0\"/g\"\0\x01icon\0i.png\0");
        assert!(file.starts_with(&start), "{file:?}");
        assert!(file.ends_with(b"\0tags\0\x08\x08\x08\x08"));
        // Python: zlib.crc32(b'"/g/m"MTF Recomp') | 0x80000000
        assert_eq!(id, NUMBER);
    }

    #[test]
    fn the_players_other_games_and_choices_stay() {
        let game = std::env::current_exe().unwrap();
        let other = b"\0Shortcuts\0\x000\0\x01appname\0Caf\xe9\0\x01exe\0\"/x\"\0\x07t\x0012345678\x08\x08\x08";
        let (one, _) = with(other, &shortcut(&game)).unwrap();
        let list = entries(&one);
        assert_eq!((list.len(), text(&list[0], b"AppName")), (2, Some(&b"Caf\xe9"[..])));
        assert_eq!(get(&list[0], b"t"), Some(&Value::Long(*b"12345678")));
        // the player names it and gives it options: adding it again changes nothing
        let mut root = read(&one).unwrap();
        let Value::Map(all) = &mut root[0].1 else { panic!() };
        let Value::Map(ours) = &mut all[1].1 else { panic!() };
        set(ours, b"LaunchOptions", Value::Text(b"--mine".into()));
        set(ours, b"AppName", Value::Text(b"Tennis".into()));
        let mut theirs = vec![];
        write(&root, &mut theirs);
        assert_eq!(with(&theirs, &shortcut(&game)).unwrap().0, theirs);
    }

    #[test]
    fn a_moved_installation_keeps_its_entry() {
        let (old, id) = with(b"", &shortcut(Path::new("/gone/m"))).unwrap();
        let (new, again) = with(&old, &shortcut(Path::new("/here/m"))).unwrap();
        let list = entries(&new);
        assert_eq!((list.len(), again), (1, id));
        assert_eq!(text(&list[0], b"Exe"), Some(&b"\"/here/m\""[..]));
        // a second installation, the first still there, is a second entry
        let here = std::env::current_exe().unwrap();
        let (two, _) = with(&with(b"", &shortcut(&here)).unwrap().0, &shortcut(Path::new("/other/m"))).unwrap();
        assert_eq!(entries(&two).len(), 2);
    }

    #[test]
    fn a_damaged_list_is_refused() {
        let (good, _) = with(b"", &shortcut(Path::new("/g/m"))).unwrap();
        for end in 1..good.len() {
            assert!(with(&good[..end], &shortcut(Path::new("/g/m"))).is_none(), "{end}");
        }
        let deep: Vec<u8> = b"\0a\0".repeat(100_000);
        assert!(read(&deep).is_none());
        assert!(with(b"\x01shortcuts\0x\0\x08", &shortcut(Path::new("/g/m"))).is_none());
    }

    #[test]
    fn every_user_gets_it_and_the_players_pictures_stay() {
        let dir = std::env::temp_dir().join(format!("mtf-steam-{}", std::process::id()));
        let game = shortcut(Path::new("/g/m"));
        let mut drawn = vec![];
        let mut draw = |size, path: &Path| {
            drawn.push(size);
            fs::write(path, b"ours").map_err(|e| e.to_string())
        };
        let mut steam = Steam { dir: dir.clone(), running: false };
        assert_eq!(add(None, &game, &mut draw), Err(Refused::Absent));
        assert_eq!(add(Some(&steam), &game, &mut draw), Err(Refused::Absent));
        for user in ["0", "12", "345", "anonymous"] {
            fs::create_dir_all(dir.join("userdata").join(user)).unwrap();
        }
        let grid = dir.join("userdata/12/config/grid");
        fs::create_dir_all(&grid).unwrap();
        fs::write(grid.join(format!("{NUMBER}p.png")), b"mine").unwrap();
        steam.running = true;
        assert_eq!(add(Some(&steam), &game, &mut draw), Err(Refused::Running));
        assert!(!dir.join("userdata/12/config/shortcuts.vdf").exists());
        steam.running = false;
        assert_eq!(add(Some(&steam), &game, &mut draw), Ok(()));
        assert_eq!(fs::read(grid.join(format!("{NUMBER}p.png"))).unwrap(), b"mine");
        assert_eq!(drawn.len(), 5);
        for (user, there) in [("0", false), ("12", true), ("345", true), ("anonymous", false)] {
            assert_eq!(dir.join("userdata").join(user).join("config/shortcuts.vdf").exists(), there, "{user}");
        }
        // a list that is not understood is told, and stays as it is
        let list = dir.join("userdata/12/config/shortcuts.vdf");
        fs::write(&list, b"what").unwrap();
        assert!(matches!(add(Some(&steam), &game, &mut |_, _| Ok(())), Err(Refused::Io(_))));
        assert_eq!(fs::read(&list).unwrap(), b"what");
        fs::remove_dir_all(dir).unwrap();
    }
}
