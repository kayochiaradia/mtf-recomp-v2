//! Headless preparation and the machine-readable readiness query.
//! doc: docs/dev/reference/setup-program.md#exit-codes

use crate::{
    engine::{self, Failure, Timing, Update},
    options::Options,
    package::Package,
    payload,
    protocol::Event,
    relay,
};
use std::{fs, io, sync::atomic::AtomicBool, time::Duration};

pub fn prepare(pkg: &Package, o: &Options) -> Result<i32, Failure> {
    let _lock = payload::claim(&o.install)?;
    payload::install(&pkg.root, &o.install, &AtomicBool::new(false))?;
    let mut cmd = pkg.command();
    let temp = o.data().join("tmp");
    fs::create_dir_all(&temp)?;
    for name in ["TMPDIR", "TEMP", "TMP"] {
        cmd.env(name, &temp);
    }
    cmd.args(o.args()).args(["--output", "recomplauncher"]);
    relay::forward(cmd, io::stdout().lock(), Duration::from_secs(3600))
}

pub fn status(pkg: &Package, o: &Options) -> Result<i32, Failure> {
    if !o.data().join("game/ready.json").is_file() {
        println!("{{\"status\":\"not-prepared\"}}");
        return Ok(113);
    }
    let mut cmd = pkg.command();
    cmd.args(o.args()).arg("--status");
    let mut issue = None;
    let mut log = String::new();
    let code = engine::run(cmd, &o.data().join("logs"), &AtomicBool::new(false), &Timing::default(), |u| match u {
        Update::Event(Event::Error { code, text, .. }) => issue = Some((code, text)),
        Update::Log(path) => log = path.display().to_string(),
        Update::Stalled(true) => eprintln!(
            "{}\n{log}",
            super::messages::text(
                &mtf_launcher_core::texts::Texts::setup(o.lang.as_deref().unwrap_or("en")),
                "stalled"
            )
        ),
        _ => (),
    })?;
    match code {
        0 => {
            println!("{{\"status\":\"prepared\"}}");
            Ok(0)
        }
        120 | 122 => {
            println!("{{\"status\":\"needs-update\"}}");
            Ok(114)
        }
        code => {
            let (key, detail) = issue.unwrap_or_else(|| ("protocol".into(), code.to_string()));
            Err(Failure::new(&key, detail, code))
        }
    }
}
