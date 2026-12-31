//! The Windows Firewall rule that lets other PCs of a private network reach the game: asked for, never made silently.
//! doc: docs/dev/reference/setup-program.md#the-firewall-rule
use std::{io, path::Path, process::Command};

/// The installed game, the only program the rule is about.
const GAME: &str = "mtf-recomp.exe";

/// The rule's name carries the installation's folder: another installation's rule is not this one's.
fn name(install: &Path) -> String {
    format!("MTF Recomp ({})", install.display())
}
/// Incoming UDP to the game alone, on networks the player marked private. The game's rooms and matches use nothing else.
fn add(install: &Path) -> String {
    format!(
        "advfirewall firewall add rule name=\"{}\" dir=in action=allow enable=yes profile=private protocol=UDP \
         program=\"{}\"",
        name(install),
        install.join(GAME).display()
    )
}
fn remove(install: &Path) -> String {
    format!("advfirewall firewall delete rule name=\"{}\"", name(install))
}

/// Asks Windows for the administrator's consent and runs netsh with it. The arguments travel in the environment, so no
/// character of a path is ever read as a command.
const SCRIPT: &str = "$ErrorActionPreference='Stop'; \
    $p=Start-Process -FilePath ([IO.Path]::Combine([Environment]::SystemDirectory,'netsh.exe')) \
    -ArgumentList $env:MTF_NETSH -Verb RunAs -WindowStyle Hidden -Wait -PassThru; exit $p.ExitCode";

fn hidden(program: &str) -> Command {
    let mut command = Command::new(program);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        command.creation_flags(CREATE_NO_WINDOW);
    }
    command
}
fn elevated(netsh: &str) -> Command {
    let mut command = hidden("powershell.exe");
    command.args(["-NoProfile", "-NonInteractive", "-Command", SCRIPT]).env("MTF_NETSH", netsh);
    command
}
fn run(netsh: &str) -> io::Result<()> {
    let out = elevated(netsh).output()?;
    if out.status.success() {
        return Ok(());
    }
    let why = String::from_utf8_lossy(&out.stderr);
    Err(io::Error::other(if why.trim().is_empty() { format!("netsh: {}", out.status) } else { why.trim().to_owned() }))
}
/// Whether this installation's rule is there; reading the rules needs no consent.
fn present(install: &Path) -> io::Result<bool> {
    let rule = format!("name={}", name(install));
    let out = hidden("netsh.exe").args(["advfirewall", "firewall", "show", "rule", &rule]).output()?;
    Ok(out.status.success())
}

/// Makes the rule; a repair that finds it asks for nothing.
pub fn allow(install: &Path) -> io::Result<()> {
    if present(install)? { Ok(()) } else { run(&add(install)) }
}
/// Takes the rule away; none is done already.
pub fn forget(install: &Path) -> io::Result<()> {
    if present(install)? { run(&remove(install)) } else { Ok(()) }
}

#[cfg(test)]
mod tests {
    use super::*;

    // Built, never run: a test changes nothing of this PC's firewall.
    #[test]
    fn the_rule_is_for_the_game_alone_on_private_networks() {
        let install = Path::new("C:/Jogos & 50% $x/MTF Recomp");
        let rule = add(install);
        for part in ["dir=in", "action=allow", "profile=private", "protocol=UDP"] {
            assert_eq!(rule.matches(part).count(), 1, "{rule}");
        }
        assert!(rule.ends_with(&format!("program=\"{}\"", install.join(GAME).display())), "{rule}");
        for wide in ["any", "public", "domain", "TCP", "remoteip", "localport"] {
            assert!(!rule.contains(wide), "{rule}");
        }
        let named = format!("name=\"{}\"", name(install));
        assert!(rule.contains(&named) && remove(install).ends_with(&named));
        assert_ne!(name(install), name(Path::new("D:/MTF Recomp")));
    }
    #[test]
    fn a_path_is_never_part_of_the_command() {
        let install = Path::new("C:/a'; calc; '$(calc)");
        let command = elevated(&add(install));
        let args: Vec<_> = command.get_args().map(|a| a.to_string_lossy().into_owned()).collect();
        assert_eq!(args, ["-NoProfile", "-NonInteractive", "-Command", SCRIPT]);
        assert!(command.get_envs().any(|(k, v)| k == "MTF_NETSH" && v.is_some_and(|v| v == add(install).as_str())));
        assert!(SCRIPT.contains("-Verb RunAs") && !SCRIPT.contains("calc"));
    }
}
