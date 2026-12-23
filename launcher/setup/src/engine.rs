//! Supervise one JSON run. The caller receives updates on its worker thread.
//! doc: docs/dev/reference/setup-program.md#runner-lifetime

use crate::{
    protocol::{self, Event, Line},
    tree,
};
use std::{
    fs::{self, File, OpenOptions},
    io::{self, BufRead, BufReader, Write},
    path::{Path, PathBuf},
    process::{Command, Stdio},
    sync::{
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

#[derive(Debug, Clone)]
pub struct Failure {
    pub key: String,
    pub detail: String,
    pub exit: i32,
}
impl Failure {
    pub fn new(key: &str, detail: impl ToString, exit: i32) -> Self {
        Self { key: key.into(), detail: detail.to_string(), exit }
    }
}
#[cfg(feature = "window")]
impl From<mtf_ui::Error> for Failure {
    fn from(e: mtf_ui::Error) -> Self {
        let key = if matches!(e, mtf_ui::Error::Asset(_)) { "tool-missing" } else { "io" };
        Self::new(key, e, 111)
    }
}
impl From<io::Error> for Failure {
    fn from(e: io::Error) -> Self {
        Self::new("io", e, 111)
    }
}

pub enum Update {
    Event(Event),
    Log(PathBuf),
    Stalled(bool),
    Detail(String),
}

pub struct Timing {
    pub silence: Duration,
    pub grace: Duration,
}
impl Default for Timing {
    fn default() -> Self {
        Self { silence: Duration::from_secs(30), grace: Duration::from_secs(5) }
    }
}

// Bound allocation even if a tool emits a whole binary blob without a newline.
fn lines(reader: impl io::Read, tx: mpsc::SyncSender<io::Result<Vec<u8>>>) {
    let mut reader = BufReader::new(reader);
    let mut line = Vec::new();
    let mut oversized = false;
    loop {
        let bytes = match reader.fill_buf() {
            Ok([]) => {
                if !line.is_empty() {
                    let _ = tx.send(Ok(line));
                }
                return;
            }
            Ok(b) => b,
            Err(e) => {
                let _ = tx.send(Err(e));
                return;
            }
        };
        let end = bytes.iter().position(|b| *b == b'\n');
        let n = end.map_or(bytes.len(), |i| i + 1);
        let keep = n.min((256 * 1024usize).saturating_sub(line.len()));
        line.extend_from_slice(&bytes[..keep]);
        oversized |= keep != n;
        reader.consume(n);
        if end.is_some() {
            if oversized {
                line.extend_from_slice(b"...");
            }
            if tx.send(Ok(std::mem::take(&mut line))).is_err() {
                return;
            }
            oversized = false;
        }
    }
}

pub fn run(
    mut cmd: Command,
    logs: &Path,
    stop: &AtomicBool,
    timing: &Timing,
    mut show: impl FnMut(Update),
) -> Result<i32, Failure> {
    fs::create_dir_all(logs)?;
    let stamp = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_nanos();
    let stem = format!("setup-ui-{}-{stamp}", std::process::id());
    let path = logs.join(format!("{stem}.log"));
    let cancel = logs.join(format!("{stem}.cancel"));
    let mut log = OpenOptions::new().create_new(true).write(true).open(&path)?;
    show(Update::Log(path.clone()));
    cmd.args(["--output", "json", "--cancel-file"])
        .arg(&cancel)
        .stdout(Stdio::piped())
        .stderr(Stdio::from(log.try_clone()?));
    let (mut child, tree) = tree::spawn(&mut cmd)?;
    let output = child.stdout.take().ok_or_else(|| Failure::new("protocol", "stdout", 112))?;
    let (tx, rx) = mpsc::sync_channel(64);
    thread::spawn(move || lines(output, tx));
    let mut last = Instant::now();
    let mut stalled = false;
    let mut deadline = None;
    let mut done = None;
    let mut eof = false;
    let result = (|| loop {
        if stop.load(Ordering::Acquire) && deadline.is_none() {
            File::create_new(&cancel)?;
            deadline = Some(Instant::now() + timing.grace);
        }
        if deadline.is_some_and(|end| Instant::now() >= end) {
            return Ok(124);
        }
        if last.elapsed() > timing.silence && !stalled {
            stalled = true;
            show(Update::Stalled(true));
        }
        if eof {
            if let Some(status) = child.try_wait()? {
                let actual = status.code();
                if actual.is_some() && actual == done {
                    return Ok(done.unwrap_or(112));
                }
                return Err(Failure::new("protocol", format!("{status}, {done:?}"), 112));
            }
            thread::sleep(Duration::from_millis(40));
            continue;
        }
        match rx.recv_timeout(Duration::from_millis(50)) {
            Ok(Ok(line)) => match protocol::decode(&line) {
                Ok(Line::Event(ev)) => {
                    last = Instant::now();
                    if stalled {
                        show(Update::Stalled(false));
                        stalled = false;
                    }
                    if let Event::Done { exit, .. } = ev {
                        done = Some(exit);
                    }
                    show(Update::Event(ev));
                }
                Ok(Line::Noise) => {
                    log.write_all(&line)?;
                    log.flush()?;
                    show(Update::Detail(String::from_utf8_lossy(&line).trim_end().to_owned()));
                }
                Err(key) => return Err(Failure::new(key, String::from_utf8_lossy(&line), 112)),
            },
            Ok(Err(e)) => return Err(e.into()),
            Err(mpsc::RecvTimeoutError::Disconnected) => eof = true,
            Err(mpsc::RecvTimeoutError::Timeout) => (),
        }
    })();
    if result.is_err() || deadline.is_some() || child.try_wait()?.is_none() {
        tree.kill()?;
        child.wait()?;
    }
    if deadline.is_some() && cancel.exists() {
        fs::remove_file(cancel)?;
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicUsize;
    static NUMBER: AtomicUsize = AtomicUsize::new(0);
    fn fake(script: &str, cancel: bool) -> (Result<i32, Failure>, Vec<Update>) {
        exercise(script, |u| cancel && matches!(u, Update::Stalled(true)))
    }
    fn exercise(script: &str, should_cancel: impl Fn(&Update) -> bool) -> (Result<i32, Failure>, Vec<Update>) {
        let logs = std::env::temp_dir().join(format!(
            "mtf-test-{}-{}",
            std::process::id(),
            NUMBER.fetch_add(1, Ordering::Relaxed)
        ));
        let python = crate::test_python();
        #[cfg(windows)]
        let mut cmd = Command::new(python);
        #[cfg(unix)]
        let mut cmd = {
            let mut c = Command::new("setsid");
            c.arg(python);
            c
        };
        cmd.args(["-u", "-c", script]);
        let mut updates = vec![];
        let stop = AtomicBool::new(false);
        let timing = Timing { silence: Duration::from_millis(120), grace: Duration::from_millis(500) };
        let result = run(cmd, &logs, &stop, &timing, |u| {
            if should_cancel(&u) {
                stop.store(true, Ordering::Release);
            }
            updates.push(u);
        });
        assert!(!fs::read_dir(&logs).unwrap().flatten().any(|e| e.path().extension().is_some_and(|x| x == "cancel")));
        fs::remove_dir_all(logs).unwrap();
        (result, updates)
    }
    #[test]
    fn split_lines_noise_stall_and_recovery() {
        let (result, updates) = fake(
            "import sys,time\nprint('noise')\nsys.stdout.write('{')\nsys.stdout.flush()\ntime.sleep(.3)\nprint('\"v\":1,\"type\":\"done\",\"result\":\"current\",\"exit\":0}')",
            false,
        );
        assert_eq!(result.unwrap(), 0);
        assert!(updates.iter().any(|u| matches!(u,Update::Detail(s) if s=="noise")));
        assert!(updates.iter().any(|u| matches!(u, Update::Stalled(true))));
        assert!(updates.iter().any(|u| matches!(u, Update::Stalled(false))));
    }
    #[test]
    fn bad_version_missing_done_and_exit_mismatch_are_failures() {
        for (script, key) in [
            ("print('{\"v\":4,\"type\":\"done\"}')", "version"),
            ("pass", "protocol"),
            ("print('{\"v\":1,\"type\":\"done\",\"result\":\"failed\",\"exit\":121}')", "protocol"),
        ] {
            assert_eq!(fake(script, false).0.unwrap_err().key, key);
        }
    }
    #[test]
    fn forced_cancellation_releases_a_grandchilds_socket() {
        // A descendant owns the listening socket, while its parent ignores the cancel file.
        let (out, updates) = exercise(
            r#"import subprocess,sys,time
subprocess.Popen([sys.executable,'-u','-c',"import socket,time; s=socket.socket(); s.bind(('127.0.0.1',0)); s.listen(); print(s.getsockname()[1]); time.sleep(30)"])
time.sleep(30)"#,
            |u| matches!(u,Update::Detail(port) if port.trim().parse::<u16>().is_ok()),
        );
        assert_eq!(out.unwrap(), 124);
        let port = updates
            .into_iter()
            .find_map(|u| match u {
                Update::Detail(s) => s.trim().parse::<u16>().ok(),
                _ => None,
            })
            .unwrap();
        let addr = (std::net::Ipv4Addr::LOCALHOST, port);
        let deadline = Instant::now() + Duration::from_secs(2);
        loop {
            if std::net::TcpListener::bind(addr).is_ok() {
                break;
            }
            assert!(Instant::now() < deadline, "grandchild still holds the socket");
            thread::sleep(Duration::from_millis(20));
        }
    }
    #[test]
    fn cooperative_and_unresponsive_runners_both_cancel() {
        let script = "import sys,time,pathlib\np=pathlib.Path(sys.argv[-1])\nwhile not p.exists(): time.sleep(.02)\nprint('{\"v\":1,\"type\":\"done\",\"result\":\"cancelled\",\"exit\":124}')\nsys.exit(124)";
        assert_eq!(fake(script, true).0.unwrap(), 124);
        assert_eq!(fake("import time; time.sleep(60)", true).0.unwrap(), 124);
    }
}
