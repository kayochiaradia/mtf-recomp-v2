//! The tests' stand-in for the game (tests/run.rs puts it where mtf-recomp.exe goes). A console program, as the game
//! is. It writes down how it was started, then runs the steps of `MTF_TEST_CHILD` (`|` between them):
//!
//! - `say:<line>`: the line on standard error, as the game's report;
//! - `exit:<code>`: ends with that code;
//! - `sleep:<ms>`: waits, answering its window's messages;
//! - `window`: opens a window, minimized and not activated (a test never takes the keyboard);
//! - `restart`: starts itself again with the same command line, as the game's settings menu does
//!   (`plat_process_start`: no inherited handles, no flags); that run takes `MTF_TEST_CHILD_AFTER_RESTART`.
//!
//! `MTF_TEST_CHILD_OUT` names the file each start appends to: `pid`, program, working folder and arguments, separated
//! by tabs, the arguments by U+001F.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, reason = "a test helper stops at the first surprise")]

use std::io::Write;
use std::time::{Duration, Instant};

const RESTARTED: &str = "MTF_TEST_CHILD_RESTARTED";

fn main() {
    let restarted = std::env::var_os(RESTARTED).is_some();
    let steps =
        std::env::var(if restarted { "MTF_TEST_CHILD_AFTER_RESTART" } else { "MTF_TEST_CHILD" }).unwrap_or_default();
    record();
    for step in steps.split('|').filter(|s| !s.is_empty()) {
        let (what, arg) = step.split_once(':').unwrap_or((step, ""));
        match what {
            "say" => eprintln!("{arg}"),
            "exit" => std::process::exit(arg.parse().unwrap()),
            "sleep" => wait(Duration::from_millis(arg.parse().unwrap())),
            "window" => os::open_window(),
            "restart" => os::restart(),
            _ => panic!("launcher-test-child: unknown step {step}"),
        }
    }
}

fn record() {
    let Some(out) = std::env::var_os("MTF_TEST_CHILD_OUT") else {
        return;
    };
    let args: Vec<String> = std::env::args().skip(1).collect();
    let line = format!(
        "{}\t{}\t{}\t{}\n",
        std::process::id(),
        std::env::current_exe().unwrap().display(),
        std::env::current_dir().unwrap().display(),
        args.join("\u{1f}")
    );
    let mut f = std::fs::OpenOptions::new().create(true).append(true).open(out).unwrap();
    f.write_all(line.as_bytes()).unwrap();
}

fn wait(d: Duration) {
    let end = Instant::now() + d;
    while Instant::now() < end {
        os::pump();
        std::thread::sleep(Duration::from_millis(10));
    }
}

#[cfg(windows)]
mod os {
    use std::ptr;

    use windows_sys::Win32::Foundation::CloseHandle;
    use windows_sys::Win32::System::Environment::GetCommandLineW;
    use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows_sys::Win32::System::Threading::{CreateProcessW, PROCESS_INFORMATION, STARTUPINFOW};
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        CW_USEDEFAULT, CreateWindowExW, DefWindowProcW, DispatchMessageW, MSG, PM_REMOVE, PeekMessageW, RegisterClassW,
        SW_SHOWMINNOACTIVE, ShowWindow, TranslateMessage, WNDCLASSW, WS_OVERLAPPEDWINDOW,
    };

    fn wide(s: &str) -> Vec<u16> {
        s.encode_utf16().chain(std::iter::once(0)).collect()
    }

    pub fn open_window() {
        let class = wide("launcher-test-child");
        let title = wide("launcher test child");
        // SAFETY: the class and title strings outlive the calls; DefWindowProcW is a valid window procedure; the
        // module handle of this program (null name) needs no closing.
        unsafe {
            let instance = GetModuleHandleW(ptr::null());
            let wc = WNDCLASSW {
                lpfnWndProc: Some(DefWindowProcW),
                hInstance: instance,
                lpszClassName: class.as_ptr(),
                ..Default::default()
            };
            RegisterClassW(&wc);
            let hwnd = CreateWindowExW(
                0,
                class.as_ptr(),
                title.as_ptr(),
                WS_OVERLAPPEDWINDOW,
                CW_USEDEFAULT,
                CW_USEDEFAULT,
                320,
                200,
                ptr::null_mut(),
                ptr::null_mut(),
                instance,
                ptr::null(),
            );
            assert!(!hwnd.is_null(), "launcher-test-child: no window");
            ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
        }
    }

    pub fn pump() {
        let mut msg = MSG::default();
        // SAFETY: msg is a local MSG the calls fill and read; the messages are this thread's.
        unsafe {
            while PeekMessageW(&mut msg, ptr::null_mut(), 0, 0, PM_REMOVE) != 0 {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }

    /// As runtime/platform/win32/plat_win32_window.c's plat_process_start: CreateProcessW with the program's own
    /// path, the same command line, no inherited handles and no flags (so the console is the parent's).
    pub fn restart() {
        // SAFETY: the child is single-threaded here (the variable is read by the new process, not by this one).
        unsafe { std::env::set_var(super::RESTARTED, "1") };
        let program = wide(&std::env::current_exe().unwrap().to_string_lossy());
        // SAFETY: GetCommandLineW's string lives as long as the process; it is copied, as CreateProcessW may write
        // to the command line it is given.
        let mut line: Vec<u16> = unsafe {
            let p = GetCommandLineW();
            let len = (0..).take_while(|&i| *p.add(i) != 0).count();
            std::slice::from_raw_parts(p, len + 1).to_vec()
        };
        let si = STARTUPINFOW { cb: size_of::<STARTUPINFOW>() as u32, ..Default::default() };
        let mut pi = PROCESS_INFORMATION::default();
        // SAFETY: every pointer is to a local that outlives the call; the handles it returns are closed below.
        unsafe {
            let ok = CreateProcessW(
                program.as_ptr(),
                line.as_mut_ptr(),
                ptr::null(),
                ptr::null(),
                0,
                0,
                ptr::null(),
                ptr::null(),
                &si,
                &mut pi,
            );
            assert!(ok != 0, "launcher-test-child: the restart did not start");
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
    }
}

#[cfg(not(windows))]
mod os {
    pub fn open_window() {}
    pub fn pump() {}
    pub fn restart() {
        panic!("launcher-test-child: restart is the Windows game's");
    }
}
