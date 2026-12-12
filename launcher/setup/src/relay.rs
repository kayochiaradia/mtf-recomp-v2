//! Forward the runner's RecompLauncher byte stream and enforce its silence limit.
//! doc: docs/dev/reference/setup-program.md#runner-lifetime
use crate::{engine::Failure, tree};
use std::{
    io::{Read, Write},
    process::{Command, Stdio},
    sync::mpsc,
    thread,
    time::{Duration, Instant},
};

pub fn forward(mut cmd: Command, mut out: impl Write, timeout: Duration) -> Result<i32, Failure> {
    cmd.stdout(Stdio::piped()).stderr(Stdio::inherit());
    let (mut child, tree) = tree::spawn(&mut cmd)?;
    let mut pipe = child.stdout.take().ok_or_else(|| Failure::new("protocol", "stdout", 112))?;
    let (tx, rx) = mpsc::sync_channel(2);
    thread::spawn(move || {
        let mut buf = [0u8; 8192];
        loop {
            match pipe.read(&mut buf) {
                Ok(0) => break,
                Ok(n) => {
                    if tx.send(Ok(buf[..n].to_vec())).is_err() {
                        break;
                    }
                }
                Err(e) => {
                    let _ = tx.send(Err(e));
                    break;
                }
            }
        }
    });
    let mut last = Instant::now();
    let mut eof = false;
    let result = (|| loop {
        if last.elapsed() >= timeout {
            return Err(Failure::new("stalled", "--prepare", 115));
        }
        if eof {
            if let Some(s) = child.try_wait()? {
                return s.code().ok_or_else(|| Failure::new("protocol", s, 112));
            }
            thread::sleep(Duration::from_millis(30));
            continue;
        }
        match rx.recv_timeout(timeout.saturating_sub(last.elapsed())) {
            Ok(bytes) => {
                out.write_all(&bytes?)?;
                out.flush()?;
                last = Instant::now();
            }
            Err(mpsc::RecvTimeoutError::Disconnected) => eof = true,
            Err(mpsc::RecvTimeoutError::Timeout) => return Err(Failure::new("stalled", "--prepare", 115)),
        }
    })();
    if result.is_err() {
        tree.kill()?;
        child.wait()?;
    }
    result
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn no_newline_is_needed_and_an_open_silent_pipe_times_out() {
        let python = std::env::var_os("MTF_SETUP_TEST_PYTHON")
            .unwrap_or_else(|| if cfg!(windows) { "python".into() } else { "python3".into() });
        #[cfg(windows)]
        let mut cmd = Command::new(python);
        #[cfg(unix)]
        let mut cmd = {
            let mut c = Command::new("setsid");
            c.arg(python);
            c
        };
        cmd.args([
            "-u",
            "-c",
            "import sys,time; sys.stdout.write('progress 0.1 '); sys.stdout.flush(); time.sleep(30)",
        ]);
        let mut bytes = vec![];
        assert_eq!(forward(cmd, &mut bytes, Duration::from_secs(2)).unwrap_err().exit, 115);
        assert_eq!(bytes, b"progress 0.1 ");
    }
}
