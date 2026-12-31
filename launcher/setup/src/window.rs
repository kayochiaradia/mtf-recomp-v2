//! Own the wizard controller, destination lock and runner workers outside the UI thread.
//! doc: docs/dev/reference/setup-program.md#runner-lifetime
use crate::{
    demo,
    engine::{self, Failure, Timing, Update},
    firewall,
    model::{Check, Model, Page, Work},
    options::{Mode, Options},
    package::Package,
    payload, search, shortcuts, view,
};
use mtf_launcher_core::{
    install::INSTALL_MARKER,
    texts::{Texts, languages},
};
use std::{
    fs,
    io::{self, Read, Seek, SeekFrom},
    path::{Path, PathBuf},
    process::Command,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    thread,
    time::{Duration, Instant},
};

pub(crate) enum Input {
    Action(String, String),
    Update(Update),
    Found(Vec<PathBuf>),
    End(Work, Result<i32, Failure>),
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
                if work == Work::Search {
                    let _ = tx.send(Input::Found(search::copies(&pkg.root, &cancel)));
                    return Ok(0);
                }
                let preview = match work {
                    Work::Welcome => "welcome",
                    Work::Copy => "copy",
                    _ => "location",
                };
                cmd.args(["--preview", preview]);
                std::env::temp_dir().join(format!("mtf-setup-previews-{}", std::process::id()))
            };
            engine::run(cmd, &logs, &cancel, &Timing::default(), |u| {
                let _ = tx.send(Input::Update(u));
            })
        };
        let _ = tx.send(Input::End(work, run()));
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
    location_lock: Option<payload::Claim>,
    /// Copies the search found that are still to be checked, the best last.
    candidates: Vec<PathBuf>,
    tx: mpsc::Sender<Input>,
    demo: bool,
    close_after_cancel: bool,
    details: bool,
    clipboard: Option<arboard::Clipboard>,
}
impl Window {
    fn work(&mut self, w: Work) {
        // told on the first page, before the lock is written there; the package's own folder is one of those refused
        if w == Work::Location
            && let Err(error) = payload::check(&self.opts.install)
        {
            self.m.begin(w);
            self.m.finish(Err(error));
            return;
        }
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
    /// The next check the first page needs by itself: the copy the player gave or an earlier run recorded, else the
    /// ones a search finds until one passes, then the folder.
    fn follow(&mut self, done: Work) -> Option<Work> {
        let recorded = || self.opts.data().join("game/setup-state.json").is_file();
        match done {
            Work::Welcome if !self.m.usable => None,
            Work::Welcome if self.opts.game.is_some() || recorded() => Some(Work::Copy),
            Work::Welcome => Some(Work::Search),
            Work::Search | Work::Copy if !self.m.copy.ok => {
                self.opts.game = Some(self.candidates.pop()?);
                self.m.found = true;
                Some(Work::Copy)
            }
            Work::Copy => Some(Work::Location),
            _ => None,
        }
    }
    fn make_shortcuts(&mut self) {
        if let Err(e) = shortcuts::make(&self.opts.install, payload::LAUNCHER, self.m.shortcuts) {
            self.m.warnings.push(("shortcut-failed".into(), String::new()));
            self.m.detail(e.to_string());
        }
    }
    /// Windows asks for its consent here; a refusal leaves the game installed and is told on Done.
    fn open_firewall(&mut self) {
        if self.m.firewall == Some(true)
            && let Err(e) = firewall::allow(&self.opts.install)
        {
            self.m.warnings.push(("firewall-failed".into(), String::new()));
            self.m.detail(e.to_string());
        }
    }
    fn system_action(&mut self, id: &str, value: String) -> Result<(), String> {
        if id == "clipboard" {
            let clipboard = match &mut self.clipboard {
                Some(c) => c,
                None => self.clipboard.insert(arboard::Clipboard::new().map_err(|e| e.to_string())?),
            };
            return clipboard.set_text(value).map_err(|e| e.to_string());
        }
        if !value.starts_with("https://") {
            return Err(value);
        }
        #[cfg(windows)]
        let mut cmd = {
            let mut cmd = Command::new("rundll32.exe");
            cmd.arg("url.dll,FileProtocolHandler");
            cmd
        };
        #[cfg(not(windows))]
        let mut cmd = Command::new("xdg-open");
        cmd.arg(value).spawn().map(|_| ()).map_err(|e| e.to_string())
    }
    fn action(&mut self, id: &str, value: String) -> Result<bool, Failure> {
        if id == "clipboard" || id == "url" {
            if let Err(detail) = self.system_action(id, value) {
                self.m.issue = Some("io".into());
                self.m.detail(detail);
            }
            return Ok(true);
        }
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
        if self.demo && !matches!(id, "details" | "language") {
            return Ok(true);
        }
        // the player need not wait for the search
        let free = id == "game" && self.m.work == Some(Work::Search);
        if self.job.is_some()
            && !free
            && !matches!(id, "cancel" | "stop" | "resume" | "details" | "language" | "toggle")
        {
            return Ok(true);
        }
        let task = match id {
            "next" => self.m.advance(),
            "back" => {
                self.m.back();
                None
            }
            "language" if languages().any(|s| s == value) => {
                self.t = Texts::setup(&value);
                None
            }
            "game" if self.m.page == Page::Prepare => {
                self.job = None;
                self.candidates.clear();
                self.m.found = false;
                self.opts.game = Some(value.into());
                Some(Work::Copy)
            }
            "location" if self.m.page == Page::Prepare => {
                self.location_lock = None;
                self.opts.install = value.into();
                // the runner reads the copy to say what the folder still needs
                self.m.location = Check::default();
                self.m.copy.ok.then_some(Work::Location)
            }
            "toggle" => {
                match value.as_str() {
                    "shortcut-desktop" => self.m.shortcuts.desktop ^= true,
                    "shortcut-menu" => self.m.shortcuts.menu ^= true,
                    "firewall" => self.m.firewall = self.m.firewall.map(|on| !on),
                    engine => self.m.toggle(engine),
                }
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
            // a search the player cut short by choosing a copy says nothing more
            Input::Found(_) if self.m.work != Some(Work::Search) => (),
            Input::Found(mut copies) => {
                copies.reverse();
                self.candidates = copies;
            }
            Input::End(work, _) if self.m.work != Some(work) => (),
            Input::End(work, r) => {
                self.job = None;
                self.m.finish(r);
                let repair = self.opts.install.join(INSTALL_MARKER).is_file();
                if work == Work::Location && repair && !self.m.repair {
                    self.m.shortcuts = shortcuts::Places::default(); // the first installation asked
                }
                self.m.repair = repair;
                if work == Work::Install && self.m.page == Page::Done {
                    self.make_shortcuts();
                    self.open_firewall();
                }
                if self.close_after_cancel && self.m.issue.as_deref() == Some("cancelled") {
                    return Ok(false);
                }
                if let Some(next) = self.follow(work) {
                    self.work(next);
                }
            }
            Input::Closed => return Ok(false),
        }
        Ok(true)
    }
    fn event_loop(
        &mut self,
        rx: mpsc::Receiver<Input>,
        publish: impl Fn(view::Snapshot) -> bool,
    ) -> Result<i32, Failure> {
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
                v.details.push('\n');
                v.details.push_str(&log_tail);
            } else {
                last_read = None;
            }
            if !publish(v) {
                return Ok(0);
            }
            let message = if self.job.is_some() {
                rx.recv_timeout(Duration::from_secs(1))
            } else {
                rx.recv().map_err(|_| mpsc::RecvTimeoutError::Disconnected)
            };
            match message {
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
    let demo = if let Mode::Demo(state) = &o.mode { Some(demo::model(state)?) } else { None };
    if demo.is_some() {
        o.game = Some("Mario Tennis Fever.nup".into());
        o.install = "MTF Recomp".into();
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
    let (tx, rx) = mpsc::channel();
    let t = Texts::setup(o.lang.as_deref().unwrap_or("en"));
    let root = pkg.root.clone();
    let actions = tx.clone();
    let mut window = Window {
        pkg,
        opts: o,
        t,
        job: None,
        location_lock,
        candidates: vec![],
        tx,
        demo: demo.is_some(),
        m: demo.unwrap_or_default(),
        close_after_cancel: false,
        details: false,
        clipboard: None,
    };
    let initial = view::snapshot(&window.m, &window.opts, &window.t);
    if window.demo
        && let Some(path) = std::env::var_os("MTF_SETUP_CAPTURE")
    {
        crate::capture::save(&root, &initial, Path::new(&path))?;
        return Ok(0);
    }
    crate::desktop::run(&root, initial, actions, move |publish| {
        if !window.demo {
            window.work(Work::Welcome);
            if let Some(detail) = location_warning {
                window.m.warnings.push(("folder-not-writable".into(), window.opts.install.display().to_string()));
                window.m.detail(detail);
            }
        }
        window.event_loop(rx, publish)
    })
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
        for dir in ["fonts", "kit", "brand"] {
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
            candidates: vec![],
            tx,
            demo: false,
            close_after_cancel: false,
            details: false,
            clipboard: None,
        };
        w.work(Work::Welcome);
        settle(&mut w, &rx);
        let dest = w.opts.install.clone();
        w.action("location", root.display().to_string()).unwrap();
        settle(&mut w, &rx);
        assert_eq!(w.m.location.issue.as_deref(), Some("nonempty"), "the package's own folder is no installation");
        assert!(!w.m.ready() && w.m.page == Page::Prepare);
        w.action("location", dest.display().to_string()).unwrap();
        settle(&mut w, &rx);
        assert!(w.m.ready(), "the copy and the folder are checked without a click");
        assert_eq!(w.opts.game.as_deref(), Some(Path::new("verified.nup")));
        w.action("next", String::new()).unwrap();
        assert_eq!(w.m.page, Page::Engines);
        w.action("toggle", "shortcut-desktop".into()).unwrap();
        w.action("toggle", "shortcut-menu".into()).unwrap();
        assert_eq!(w.m.shortcuts, shortcuts::Places::default(), "the test leaves no shortcut behind");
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

    /// Closing the window while preparation runs asks first; a second close request keeps the question open.
    #[test]
    fn closing_during_preparation_asks_before_stopping() {
        let (tx, _rx) = mpsc::channel();
        let root = std::env::temp_dir();
        let mut w = Window {
            pkg: Package { root: root.clone(), python: "python".into(), runner: root.join("none.py") },
            opts: Options::parse([], &root, None).unwrap(),
            m: Model::default(),
            t: Texts::setup("en"),
            job: None,
            location_lock: None,
            candidates: vec![],
            tx,
            demo: false,
            close_after_cancel: false,
            details: false,
            clipboard: None,
        };
        assert!(!w.action("close", String::new()).unwrap(), "idle pages close at once");
        w.m.page = Page::Progress;
        assert!(w.action("close", String::new()).unwrap());
        assert_eq!(w.m.page, Page::Confirm);
        assert!(w.close_after_cancel);
        assert!(w.action("close", String::new()).unwrap());
        assert_eq!(w.m.page, Page::Confirm);
    }
}
