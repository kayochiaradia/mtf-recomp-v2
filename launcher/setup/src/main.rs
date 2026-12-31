#![cfg_attr(windows, windows_subsystem = "windows")]

use mtf_launcher_core::texts::{self, Texts};
use mtf_setup::{
    engine::Failure,
    firewall, headless, messages,
    options::{Mode, Options},
    package::Package,
};
use std::{env, process::ExitCode};

fn preferred() -> String {
    #[cfg(windows)]
    let tags = mtf_launcher::system::ui_languages();
    #[cfg(unix)]
    let tags = texts::posix_languages(|k| env::var(k).ok());
    texts::choose(&tags).into()
}

fn start(lang: &mut String) -> Result<i32, Failure> {
    let exe = env::current_exe()?;
    let root = exe.parent().ok_or_else(|| Failure::new("io", exe.display(), 111))?;
    let mut o = Options::parse(env::args_os().skip(1), root, env::var_os("RECOMPLAUNCHER_DATA"))?;
    if let Some(l) = &o.lang {
        if !texts::languages().any(|tag| tag == l) {
            return Err(Failure::new("usage", l, 110));
        }
        lang.clone_from(l);
    } else {
        o.lang = Some(lang.clone());
    }
    if o.mode == Mode::FirewallRemove {
        firewall::forget(&o.install)?;
        return Ok(0);
    }
    let pkg = if matches!(o.mode, Mode::Demo(_)) {
        Ok(Package { root: root.into(), python: Default::default(), runner: Default::default() })
    } else {
        Package::locate(root, |k| env::var_os(k))
    }
    .map_err(|(key, path)| {
        let name = if key == "python" { "MTF_SETUP_PYTHON" } else { "MTF_SETUP_RUNNER" };
        Failure::new(key, format!("{} ({name})", path.display()), 111)
    })?;
    match o.mode {
        Mode::Prepare => headless::prepare(&pkg, &o),
        Mode::Status => headless::status(&pkg, &o),
        #[cfg(feature = "window")]
        _ => mtf_setup::window::run(pkg, o),
        #[cfg(not(feature = "window"))]
        _ => Err(Failure::new("tool-missing", "window", 111)),
    }
}

fn main() -> ExitCode {
    let mut lang = preferred();
    match start(&mut lang) {
        Ok(code) => ExitCode::from(code as u8),
        Err(error) => {
            let t = Texts::setup(&lang);
            let msg = format!("{}\n{}", messages::problem(&t, &error.key), error.detail);
            eprintln!("{msg}");
            #[cfg(windows)]
            if env::var_os("MTF_SETUP_CAPTURE").is_none()
                && !env::args_os().skip(1).any(|s| s == "--prepare" || s == "--status" || s == "--play")
            {
                mtf_launcher::system::message_box(&messages::text(&t, "welcome"), &msg);
            }
            ExitCode::from(error.exit as u8)
        }
    }
}
