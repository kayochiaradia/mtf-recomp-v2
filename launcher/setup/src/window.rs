//! Own the widget host, async runner worker and UI action dispatch.
//! doc: docs/dev/reference/setup-program.md#runner-lifetime
use crate::{
    demo,
    engine::{self, Failure, Timing, Update},
    model::{Model, Page, Work},
    options::{Mode, Options},
    package::Package,
    payload, view,
};
use mtf_launcher_core::{
    install::INSTALL_MARKER,
    texts::{Texts, languages},
};
use std::{
    fs,
    io::{self, BufRead, BufReader, Read, Seek, SeekFrom, Write},
    path::Path,
    process::{Command, Stdio},
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    thread,
    time::{Duration, Instant},
};

enum Input {
    Action(String, String),
    Update(Update),
    End(Result<i32, Failure>),
    Closed,
}
struct Job {
    stop: Arc<AtomicBool>,
    thread: Option<thread::JoinHandle<()>>,
    started: Instant,
}
impl Drop for Job {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Release);
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

fn start(pkg: Package, mut opts: Options, model: &mut Model, work: Work, tx: mpsc::Sender<Input>) -> Job {
    opts.engines = model.accepted.clone();
    opts.licenses =
        model.offers.values().filter(|l| opts.engines.contains(&l.engine)).map(|l| l.vendor.clone()).collect();
    if work == Work::Install
        && let Some(id) = model.retry_step.take()
    {
        opts.extra.extend(["--from".into(), id.into()]);
    }
    model.begin(work);
    let stop = Arc::new(AtomicBool::new(false));
    let cancel = stop.clone();
    let thread = thread::spawn(move || {
        let run = || {
            let mut cmd = pkg.command();
            cmd.args(opts.args());
            let logs = if work == Work::Install {
                payload::install(&pkg.root, &opts.install, &cancel)?;
                opts.data().join("logs")
            } else {
                let preview = match work {
                    Work::Welcome => "welcome",
                    Work::Copy => "copy",
                    _ => "location",
                };
                cmd.args(["--preview", preview]);
                std::env::temp_dir().join("mtf-setup-previews")
            };
            engine::run(cmd, &logs, &cancel, &Timing::default(), |u| {
                let _ = tx.send(Input::Update(u));
            })
        };
        let _ = tx.send(Input::End(run()));
    });
    Job { stop, thread: Some(thread), started: Instant::now() }
}

fn tail(path: &Path) -> io::Result<String> {
    let mut f = fs::File::open(path)?;
    let n = f.metadata()?.len().saturating_sub(4096);
    f.seek(SeekFrom::Start(n))?;
    let mut bytes = vec![];
    f.take(4096).read_to_end(&mut bytes)?;
    Ok(String::from_utf8_lossy(&bytes)
        .lines()
        .rev()
        .take(12)
        .collect::<Vec<_>>()
        .into_iter()
        .rev()
        .collect::<Vec<_>>()
        .join("\n"))
}
fn external(o: &Options, play: bool) -> io::Result<()> {
    let mut cmd = if play {
        Command::new(o.install.join(payload::LAUNCHER))
    } else {
        let mut c = Command::new(if cfg!(windows) { "explorer.exe" } else { "xdg-open" });
        c.arg(&o.install);
        c
    };
    cmd.current_dir(&o.install).env("RECOMPLAUNCHER_DATA", o.data()).spawn()?;
    Ok(())
}

struct Window {
    pkg: Package,
    opts: Options,
    m: Model,
    t: Texts,
    job: Option<Job>,
    location_lock: Option<fs::File>,
    tx: mpsc::Sender<Input>,
    demo: bool,
    close_after_cancel: bool,
    details: bool,
}
impl Window {
    fn work(&mut self, w: Work) {
        if matches!(w, Work::Location | Work::Install) && self.location_lock.is_none() {
            match payload::claim(&self.opts.install) {
                Ok(lock) => self.location_lock = Some(lock),
                Err(error) => {
                    self.m.begin(w);
                    self.m.finish(Err(error));
                    return;
                }
            }
        }
        self.job = Some(start(self.pkg.clone(), self.opts.clone(), &mut self.m, w, self.tx.clone()));
    }
    fn action(&mut self, id: &str, value: String) -> Result<bool, Failure> {
        if id == "close" {
            if self.demo {
                return Ok(false);
            }
            if self.m.page == Page::Progress {
                self.close_after_cancel = true;
                self.m.confirm();
                return Ok(true);
            }
            if self.m.page == Page::Confirm {
                return Ok(true);
            }
            return Ok(false);
        }
        if self.demo && id != "details" {
            return Ok(true);
        }
        if self.job.is_some() && !matches!(id, "cancel" | "stop" | "resume" | "details") {
            return Ok(true);
        }
        let task = match id {
            "next" => {
                let previous = self.m.page;
                let next = self.m.advance();
                if previous == Page::Welcome
                    && self.m.page == Page::Copy
                    && (self.opts.game.is_some() || self.opts.data().join("game/setup-state.json").is_file())
                {
                    Some(Work::Copy)
                } else {
                    next
                }
            }
            "back" => self.m.back(),
            "language" if languages().any(|s| s == value) => {
                self.t = Texts::setup(&value);
                None
            }
            "game" if self.m.page == Page::Copy => {
                self.opts.game = Some(value.into());
                Some(Work::Copy)
            }
            "location" if self.m.page == Page::Location => {
                self.location_lock = None;
                self.opts.install = value.into();
                Some(Work::Location)
            }
            "toggle" => {
                self.m.toggle(&value);
                None
            }
            "cancel" => {
                self.close_after_cancel = false;
                self.m.confirm();
                None
            }
            "resume" => {
                self.close_after_cancel = false;
                self.m.resume();
                None
            }
            "stop" if self.m.page == Page::Confirm => {
                if let Some(j) = &self.job {
                    j.stop.store(true, Ordering::Release)
                }
                self.m.resume();
                None
            }
            "details" => {
                self.details = value == "1";
                None
            }
            "open" | "play" if self.m.page == Page::Done => {
                external(&self.opts, id == "play")?;
                return Ok(id != "play");
            }
            _ => None,
        };
        if let Some(w) = task {
            self.work(w);
        }
        Ok(true)
    }
    fn handle(&mut self, input: Input) -> Result<bool, Failure> {
        match input {
            Input::Action(id, v) => return self.action(&id, v),
            Input::Update(Update::Event(crate::protocol::Event::Copy { path })) => self.opts.game = Some(path.into()),
            Input::Update(u) => self.m.update(u),
            Input::End(r) => {
                self.job = None;
                self.m.finish(r);
                self.m.repair = self.opts.install.join(INSTALL_MARKER).is_file();
                if self.close_after_cancel && self.m.issue.as_deref() == Some("cancelled") {
                    return Ok(false);
                }
            }
            Input::Closed => return Ok(false),
        }
        Ok(true)
    }
    fn event_loop(&mut self, rx: mpsc::Receiver<Input>, mut pipe: impl Write) -> Result<i32, Failure> {
        let mut prev = String::new();
        let mut log_tail = String::new();
        let mut last_read = None;
        loop {
            if let Some(j) = &self.job {
                self.m.elapsed = j.started.elapsed().as_secs();
            }
            let mut v = view::snapshot(&self.m, &self.opts, &self.t);
            if (self.details || self.m.page == Page::Failed) && !self.m.log.as_os_str().is_empty() && !self.demo {
                if last_read.is_none_or(|t: Instant| t.elapsed() >= Duration::from_secs(1)) {
                    log_tail = tail(&self.m.log).unwrap_or_else(|e| e.to_string());
                    last_read = Some(Instant::now());
                }
                v["details"] = format!("{}\n{}", v["details"].as_str().unwrap_or_default(), log_tail).into();
            } else {
                last_read = None;
            }
            let line = v.to_string();
            if prev != line {
                writeln!(pipe, "{line}")?;
                pipe.flush()?;
                prev = line;
            }
            match rx.recv_timeout(Duration::from_millis(180)) {
                Ok(first) => {
                    for msg in std::iter::once(first).chain(rx.try_iter().take(500)) {
                        if !self.handle(msg)? {
                            return Ok(0);
                        }
                    }
                }
                Err(mpsc::RecvTimeoutError::Disconnected) => return Err(Failure::new("io", "window", 111)),
                Err(mpsc::RecvTimeoutError::Timeout) => (),
            }
        }
    }
}

pub fn run(pkg: Package, mut o: Options) -> Result<i32, Failure> {
    let mut host = Command::new(&pkg.python);
    let mut colors = std::collections::BTreeMap::new();
    for line in include_str!("../../../runtime/ui/ui_theme.h").lines() {
        if let Some((name, rgb)) = line.strip_prefix("#define UI_C_").and_then(|s| s.split_once(" UI_HEX(0x")) {
            colors.insert(name, format!("#{}", &rgb[..6]));
        }
    }
    host.env("MTF_SETUP_THEME", serde_json::json!(colors).to_string());
    host.args(["-B", "-X", "utf8", "-u", "-c", include_str!("widgets.py")])
        .arg(&pkg.root)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    let demo = if let Mode::Demo(state) = &o.mode { Some(demo::model(state)?) } else { None };
    if demo.is_some() {
        host.arg("--demo");
        o.game = Some("Mario Tennis Fever.nup".into());
        o.install = "MTF Recomp".into();
    }
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        host.creation_flags(0x08000000);
    }
    let (location_lock, location_warning) = if demo.is_some() {
        (None, None)
    } else {
        match payload::claim(&o.install) {
            Ok(lock) => (Some(lock), None),
            Err(e) if e.exit == 123 => return Err(e),
            Err(e) => (None, Some(e.detail)),
        }
    };
    let mut child = host.spawn()?;
    let err = child.stderr.take().ok_or_else(|| Failure::new("io", "stderr", 111))?;
    let reader = thread::spawn(move || {
        let mut s = String::new();
        let _ = BufReader::new(err).take(32768).read_to_string(&mut s);
        s
    });
    let out = child.stdout.take().ok_or_else(|| Failure::new("io", "stdout", 111))?;
    let pipe = child.stdin.take().ok_or_else(|| Failure::new("io", "stdin", 111))?;
    let (tx, rx) = mpsc::channel();
    let sender = tx.clone();
    thread::spawn(move || {
        for line in BufReader::new(out).lines().map_while(Result::ok) {
            if let Ok((id, v)) = serde_json::from_str::<(String, String)>(&line)
                && sender.send(Input::Action(id, v)).is_err()
            {
                return;
            }
        }
        let _ = sender.send(Input::Closed);
    });
    let t = Texts::setup(o.lang.as_deref().unwrap_or("en"));
    let mut window = Window {
        pkg,
        opts: o,
        t,
        job: None,
        location_lock,
        tx,
        demo: demo.is_some(),
        m: demo.unwrap_or_default(),
        close_after_cancel: false,
        details: false,
    };
    if !window.demo {
        window.work(Work::Welcome);
        if let Some(detail) = location_warning {
            window.m.warnings.push(("folder-not-writable".into(), window.opts.install.display().to_string()));
            window.m.detail(detail);
        }
    }
    let result = window.event_loop(rx, pipe);
    drop(window);
    let status = child.wait()?;
    if !status.success() {
        return Err(Failure::new("tool-missing", reader.join().unwrap_or_default(), 111));
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    fn settle(w: &mut Window, rx: &mpsc::Receiver<Input>) {
        while w.m.work.is_some() {
            assert!(w.handle(rx.recv_timeout(Duration::from_secs(10)).unwrap()).unwrap());
        }
    }
    #[test]
    fn previews_offer_consent_and_retry_the_reported_step_in_the_same_installation() {
        let root = std::env::temp_dir().join(format!("mtf-wizard-flow-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        for dir in ["fonts", "kit"] {
            fs::create_dir(root.join(dir)).unwrap();
        }
        for name in [payload::LAUNCHER, "pipeline-states.txt", "SDL3.dll"] {
            fs::write(root.join(name), name).unwrap();
        }
        let runner = root.join("fake.py");
        fs::write(&runner,r#"
import json,sys
args=sys.argv[1:]
def emit(kind,**fields): print(json.dumps(dict(v=1,type=kind,**fields)))
if '--preview' in args:
    preview=args[args.index('--preview')+1]
    if preview=='welcome':
        emit('warning',code='vendor-license',fields=dict(engine='fsr',vendor='amd',license='AMD',license_url='https://example.org',files=[],total_bytes=0,commit='pin',license_sha256='hash'))
    if preview=='copy': emit('copy',path='verified.nup')
elif '--from' not in args:
    assert args[args.index('--game')+1]=='verified.nup'
    assert args[args.index('--accept-licenses')+1]=='amd'
    assert args[args.index('--vendor')+1]=='fsr'
    emit('error',code='translate-failed',step='shader-translate',text='failed');emit('done',result='failed',exit=121);sys.exit(121)
else:
    assert args[args.index('--from')+1]=='shader-translate'
    emit('warning',code='vendor-network',fields=dict(engine='fsr'))
emit('done',result='ok',exit=0)
"#).unwrap();
        let python = crate::test_python();
        let mut opts = Options::parse([], &root, None).unwrap();
        opts.install = root.join("destination");
        opts.game = Some("chosen.nup".into());
        let (tx, rx) = mpsc::channel();
        let mut w = Window {
            pkg: Package { root: root.clone(), python: python.into(), runner },
            opts,
            m: Model::default(),
            t: Texts::setup("en"),
            job: None,
            location_lock: None,
            tx,
            demo: false,
            close_after_cancel: false,
            details: false,
        };
        w.work(Work::Welcome);
        settle(&mut w, &rx);
        for page in [Page::Copy, Page::Location, Page::Engines] {
            w.action("next", String::new()).unwrap();
            settle(&mut w, &rx);
            assert_eq!(w.m.page, page);
        }
        assert_eq!(payload::claim(&w.opts.install).unwrap_err().exit, 123);
        w.action("toggle", "fsr".into()).unwrap();
        w.action("next", String::new()).unwrap();
        settle(&mut w, &rx);
        assert_eq!(w.m.page, Page::Failed);
        w.action("next", String::new()).unwrap();
        settle(&mut w, &rx);
        assert_eq!(w.m.page, Page::Done);
        assert_eq!(w.m.warnings, [("vendor-network".into(), "FSR".into())]);
        drop(w);
        fs::remove_dir_all(root).unwrap();
    }
}
