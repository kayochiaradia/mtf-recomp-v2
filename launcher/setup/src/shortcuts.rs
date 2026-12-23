//! The shortcuts to the installed launcher: on the desktop and in the system's menu of programs.
//! doc: docs/dev/reference/setup-program.md#shortcuts
use std::{io, path::Path, process::Command};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Places {
    pub desktop: bool,
    pub menu: bool,
}

/// Windows writes a shortcut through its own shell object. The paths travel in the environment, so no character in
/// them is ever read as a command.
#[cfg(windows)]
const SCRIPT: &str = "$ErrorActionPreference='Stop'; $w=New-Object -ComObject WScript.Shell; \
    foreach($f in $env:MTF_LINK_FOLDERS.Split(',')){ \
    $l=$w.CreateShortcut([IO.Path]::Combine([Environment]::GetFolderPath($f),'MTF Recomp.lnk')); \
    $l.TargetPath=$env:MTF_LINK_TARGET; $l.WorkingDirectory=$env:MTF_LINK_ROOT; $l.Save() }";

#[cfg(windows)]
pub fn make(install: &Path, launcher: &str, places: Places) -> io::Result<()> {
    use std::os::windows::process::CommandExt;
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;
    let folders: Vec<_> =
        [(places.desktop, "Desktop"), (places.menu, "Programs")].iter().filter(|p| p.0).map(|p| p.1).collect();
    if folders.is_empty() {
        return Ok(());
    }
    let out = Command::new("powershell.exe")
        .args(["-NoProfile", "-NonInteractive", "-Command", SCRIPT])
        .env("MTF_LINK_FOLDERS", folders.join(","))
        .env("MTF_LINK_TARGET", install.join(launcher))
        .env("MTF_LINK_ROOT", install)
        .creation_flags(CREATE_NO_WINDOW)
        .output()?;
    if out.status.success() {
        Ok(())
    } else {
        Err(io::Error::other(String::from_utf8_lossy(&out.stderr).trim().to_owned()))
    }
}

#[cfg(not(windows))]
pub fn make(install: &Path, launcher: &str, places: Places) -> io::Result<()> {
    use std::{fs, os::unix::fs::PermissionsExt, path::PathBuf};
    let home = std::env::var_os("HOME").map(PathBuf::from).ok_or(io::ErrorKind::NotFound)?;
    let data = std::env::var_os("XDG_DATA_HOME").map_or_else(|| home.join(".local/share"), PathBuf::from);
    // the user's desktop folder has a name in their language
    let desktop = || -> Option<PathBuf> {
        let out = Command::new("xdg-user-dir").arg("DESKTOP").output().ok()?;
        let path = String::from_utf8(out.stdout).ok()?;
        (!path.trim().is_empty()).then(|| path.trim().into())
    };
    let entry = entry(install, launcher);
    let mut folders = vec![];
    if places.desktop {
        folders.push(desktop().unwrap_or_else(|| home.join("Desktop")));
    }
    if places.menu {
        folders.push(data.join("applications"));
    }
    for folder in folders {
        fs::create_dir_all(&folder)?;
        let path = folder.join("mtf-recomp.desktop");
        fs::write(&path, &entry)?;
        fs::set_permissions(&path, fs::Permissions::from_mode(0o755))?;
    }
    Ok(())
}

/// The desktop entry's text; its Exec value quotes the path as the Desktop Entry Specification asks.
#[cfg(any(not(windows), test))]
fn entry(install: &Path, launcher: &str) -> String {
    let mut exec = String::new();
    for c in install.join(launcher).to_string_lossy().chars() {
        match c {
            '\\' => exec.push_str(r"\\\\"),
            '"' | '`' | '$' => exec.extend(['\\', '\\', c]),
            '%' => exec.push_str("%%"),
            c => exec.push(c),
        }
    }
    let plain = |s: std::borrow::Cow<str>| s.replace('\\', r"\\");
    format!(
        "[Desktop Entry]\nType=Application\nName=MTF Recomp\nExec=\"{exec}\"\nPath={}\nIcon={}\nCategories=Game;\n",
        plain(install.to_string_lossy()),
        plain(install.join("brand/logo-256.png").to_string_lossy()),
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_desktop_entry_quotes_the_path() {
        let text = entry(Path::new("/g/50% \"$x\""), "mtf-launcher");
        let exec = text.lines().find(|l| l.starts_with("Exec=")).unwrap();
        assert!(exec.starts_with(r#"Exec="/g/50%% \\"\\$x\\""#), "{exec}");
    }

    /// The real shell object writes a shortcut that leads to the launcher; made in a folder of the test's own.
    #[cfg(windows)]
    #[test]
    fn windows_makes_the_shortcut() {
        let root = std::env::temp_dir().join(format!("mtf 'link' $x {}", std::process::id()));
        std::fs::create_dir_all(&root).unwrap();
        let script = SCRIPT.replace("[Environment]::GetFolderPath($f)", "$env:MTF_LINK_ROOT");
        let out = Command::new("powershell.exe")
            .args(["-NoProfile", "-NonInteractive", "-Command", &script])
            .envs([("MTF_LINK_FOLDERS", "Desktop".as_ref()), ("MTF_LINK_ROOT", root.as_os_str())])
            .env("MTF_LINK_TARGET", root.join("MTF Recomp.exe"))
            .output()
            .unwrap();
        assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
        assert!(root.join("MTF Recomp.lnk").is_file());
        std::fs::remove_dir_all(root).unwrap();
        assert!(make(Path::new("."), "x", Places::default()).is_ok());
    }
}
