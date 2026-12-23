//! The running game's window: found among the desktop's windows by its program's path, and brought to the front the
//! way Windows allows a program started by the one in front (no attached input queues, no simulated keys:
//! `docs/dev/reference/window.md#the-focus`).

use std::collections::HashSet;
use std::path::PathBuf;

use windows_sys::Win32::Foundation::{HWND, LPARAM};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GW_OWNER, GetWindow, GetWindowThreadProcessId, IsIconic, IsWindowVisible, PostMessageW, SW_RESTORE,
    SetForegroundWindow, ShowWindow, WM_CLOSE,
};
use windows_sys::core::BOOL;

use super::process::{Process, runs_one_of};

struct Search<'a> {
    programs: &'a [PathBuf],
    not_game: HashSet<u32>,
    found: Option<(HWND, u32)>,
}

/// A visible top-level window (not owned by another) of a process running one of `programs`, and its process id.
pub fn find(programs: &[PathBuf]) -> Option<(HWND, u32)> {
    let mut search = Search { programs, not_game: HashSet::new(), found: None };
    // SAFETY: visit is called on this thread only, before EnumWindows returns, with the pointer to search given here,
    // which outlives the call; a stop from visit makes EnumWindows return FALSE, which is not an error here.
    unsafe { EnumWindows(Some(visit), (&raw mut search) as LPARAM) };
    search.found
}

unsafe extern "system" fn visit(hwnd: HWND, data: LPARAM) -> BOOL {
    // SAFETY: data is the &mut Search find passed to EnumWindows (see find); nothing else uses it meanwhile.
    let search = unsafe { &mut *(data as *mut Search) };
    // SAFETY: plain queries of a window handle Windows just gave; a window gone meanwhile only answers 0 or null.
    let top = unsafe { IsWindowVisible(hwnd) } != 0 && unsafe { GetWindow(hwnd, GW_OWNER) }.is_null();
    if !top {
        return 1;
    }
    let mut pid = 0;
    // SAFETY: as above; the id is written to a local.
    unsafe { GetWindowThreadProcessId(hwnd, &mut pid) };
    if search.not_game.contains(&pid) {
        return 1;
    }
    if Process::open(pid).is_some_and(|p| runs_one_of(&p, search.programs)) {
        search.found = Some((hwnd, pid));
        return 0; // found: stop
    }
    search.not_game.insert(pid);
    1
}

/// Asks the window to close, as its X does; false when it is gone.
pub fn close(hwnd: HWND) -> bool {
    // SAFETY: a plain call on a window handle; no pointer is passed.
    unsafe { PostMessageW(hwnd, WM_CLOSE, 0, 0) != 0 }
}

/// Shows the window if it is minimized and asks Windows to bring it to the front.
pub fn bring(hwnd: HWND) {
    // SAFETY: plain calls on a window handle; a window closed meanwhile makes them fail without effect.
    unsafe {
        if IsIconic(hwnd) != 0 {
            ShowWindow(hwnd, SW_RESTORE);
        }
        SetForegroundWindow(hwnd);
    }
}
