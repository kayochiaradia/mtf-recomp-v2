//! Other processes: waiting for one and reading its exit code, its program's path, and finding a running game.

use std::ffi::OsString;
use std::os::windows::ffi::OsStringExt;
use std::path::PathBuf;

use mtf_launcher_core::install::path_key;
use windows_sys::Win32::Foundation::WAIT_OBJECT_0;
use windows_sys::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPPROCESS,
};
use windows_sys::Win32::System::Threading::{
    GetExitCodeProcess, INFINITE, OpenProcess, PROCESS_NAME_WIN32, PROCESS_QUERY_LIMITED_INFORMATION,
    PROCESS_SYNCHRONIZE, PROCESS_TERMINATE, QueryFullProcessImageNameW, TerminateProcess, WaitForSingleObject,
};

use super::handle::Handle;

/// How long an ended process has to be gone.
const END_WAIT_MS: u32 = 5000;

pub struct Process(Handle);

impl Process {
    /// Opens process `pid` to wait for it and read its name and exit code.
    pub fn open(pid: u32) -> Option<Process> {
        // SAFETY: a plain call; a process that is gone or not ours gives a null handle, refused by Handle::new.
        let raw = unsafe { OpenProcess(PROCESS_SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, 0, pid) };
        Handle::new(raw).map(Process)
    }

    pub fn raw(&self) -> windows_sys::Win32::Foundation::HANDLE {
        self.0.raw()
    }

    pub fn wait(&self) {
        // SAFETY: the handle is valid and was opened with SYNCHRONIZE.
        unsafe { WaitForSingleObject(self.0.raw(), INFINITE) };
    }

    pub fn exit_code(&self) -> Option<u32> {
        let mut code = 0;
        // SAFETY: the handle is valid with query rights; the code is written to a local.
        (unsafe { GetExitCodeProcess(self.0.raw(), &mut code) } != 0).then_some(code)
    }

    /// The full path of the process's program.
    pub fn program(&self) -> Option<PathBuf> {
        let mut buf = vec![0u16; 32_768];
        let mut len = buf.len() as u32;
        // SAFETY: buf holds len UTF-16 units; Windows writes at most that many and the length it wrote into len.
        let ok = unsafe { QueryFullProcessImageNameW(self.0.raw(), PROCESS_NAME_WIN32, buf.as_mut_ptr(), &mut len) };
        (ok != 0).then(|| PathBuf::from(OsString::from_wide(&buf[..len as usize])))
    }
}

/// Whether `p` runs one of `programs` (compared as Windows compares paths).
pub fn runs_one_of(p: &Process, programs: &[PathBuf]) -> bool {
    p.program().is_some_and(|path| programs.iter().any(|g| path_key(g) == path_key(&path)))
}

/// The id of a running process of one of `programs`.
pub fn running(programs: &[PathBuf]) -> Option<u32> {
    let names: Vec<String> =
        programs.iter().filter_map(|p| p.file_name()).map(|n| n.to_string_lossy().to_lowercase()).collect();
    // SAFETY: a snapshot of the processes; a failure is INVALID_HANDLE_VALUE, refused by Handle::new.
    let snap = Handle::new(unsafe { CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) })?;
    let mut entry = PROCESSENTRY32W { dwSize: size_of::<PROCESSENTRY32W>() as u32, ..Default::default() };
    // SAFETY: the snapshot handle is valid and entry is a PROCESSENTRY32W with its size set, as the call requires.
    let mut more = unsafe { Process32FirstW(snap.raw(), &mut entry) } != 0;
    while more {
        let len = entry.szExeFile.iter().position(|&c| c == 0).unwrap_or(entry.szExeFile.len());
        let name = String::from_utf16_lossy(&entry.szExeFile[..len]).to_lowercase();
        if names.contains(&name) && Process::open(entry.th32ProcessID).is_some_and(|p| runs_one_of(&p, programs)) {
            return Some(entry.th32ProcessID);
        }
        // SAFETY: as for Process32FirstW.
        more = unsafe { Process32NextW(snap.raw(), &mut entry) } != 0;
    }
    None
}

/// Ends process `pid` and waits until it is gone; false when Windows refuses.
pub fn end(pid: u32) -> bool {
    // SAFETY: a plain call; a process that is gone or not ours gives a null handle, refused by Handle::new.
    let Some(p) = Handle::new(unsafe { OpenProcess(PROCESS_TERMINATE | PROCESS_SYNCHRONIZE, 0, pid) }) else {
        return false;
    };
    // SAFETY: the handle is valid and was opened with the rights both calls need.
    unsafe { TerminateProcess(p.raw(), 1) != 0 && WaitForSingleObject(p.raw(), END_WAIT_MS) == WAIT_OBJECT_0 }
}
