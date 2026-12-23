//! The user's interface languages, the one-instance lock, Steam's folder and the message box.

use std::ffi::OsString;
use std::os::windows::ffi::OsStringExt;
use std::path::PathBuf;
use std::ptr;

use windows_sys::Win32::Foundation::{ERROR_ALREADY_EXISTS, ERROR_SUCCESS, GetLastError};
use windows_sys::Win32::Globalization::{GetUserPreferredUILanguages, MUI_LANGUAGE_NAME};
use windows_sys::Win32::System::Registry::{HKEY_CURRENT_USER, RRF_RT_REG_SZ, RegGetValueW};
use windows_sys::Win32::System::Threading::CreateMutexW;
use windows_sys::Win32::UI::WindowsAndMessaging::{MB_ICONERROR, MB_OK, MB_SETFOREGROUND, MessageBoxW};

use super::handle::{Handle, wide};

/// The user's display languages, most preferred first, as names ("pt-BR", "en-US").
pub fn ui_languages() -> Vec<String> {
    let (mut count, mut len) = (0u32, 0u32);
    // SAFETY: a null buffer asks for the length only, written to the locals.
    if unsafe { GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &mut count, ptr::null_mut(), &mut len) } == 0 {
        return Vec::new();
    }
    let mut buf = vec![0u16; len as usize];
    // SAFETY: buf holds the len units the first call asked for; Windows writes the names into it, each ended by NUL.
    if unsafe { GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &mut count, buf.as_mut_ptr(), &mut len) } == 0 {
        return Vec::new();
    }
    buf.split(|&c| c == 0).filter(|s| !s.is_empty()).map(String::from_utf16_lossy).collect()
}

/// The installation's lock: a named mutex of the user's session, held while the launcher lives.
pub enum Instance {
    /// This launcher is the installation's only one: the lock lasts as long as the handle (none when Windows could
    /// make no mutex at all: one instance cannot be told then, and the game starts).
    Only(Option<Handle>),
    /// Another launcher of the installation holds it.
    Another,
}

pub fn claim(key: &str) -> Instance {
    let name = wide(format!("Local\\{key}"));
    // SAFETY: no security attributes, not owned, a NUL-terminated name that outlives the call. GetLastError is read
    // right after, on the same thread, as CreateMutexW documents for an existing mutex.
    let (raw, last) = unsafe { (CreateMutexW(ptr::null(), 0, name.as_ptr()), GetLastError()) };
    match Handle::new(raw) {
        Some(_) if last == ERROR_ALREADY_EXISTS => Instance::Another,
        handle => Instance::Only(handle),
    }
}

/// Where Steam says it is installed, when that folder is there.
pub fn steam_dir() -> Option<PathBuf> {
    let (key, name) = (wide("Software\\Valve\\Steam"), wide("SteamPath"));
    let mut buf = vec![0u16; 1024];
    let mut bytes = (buf.len() * 2) as u32;
    // SAFETY: two NUL-terminated names that outlive the call; buf holds `bytes` bytes, and Windows writes at most that
    // many, a text ended by NUL (RRF_RT_REG_SZ), and its length in bytes back.
    let result = unsafe {
        let to = buf.as_mut_ptr().cast();
        RegGetValueW(HKEY_CURRENT_USER, key.as_ptr(), name.as_ptr(), RRF_RT_REG_SZ, ptr::null_mut(), to, &mut bytes)
    };
    let len = buf.iter().position(|&c| c == 0)?;
    // Steam writes it with slashes
    let dir = PathBuf::from(OsString::from_wide(&buf[..len]).to_string_lossy().replace('/', "\\"));
    (result == ERROR_SUCCESS && dir.is_dir()).then_some(dir)
}

/// A message box with an error sign and an OK button; returns when the player closes it. It asks to come to the
/// front, which Windows grants or turns into a flashing taskbar button.
pub fn message_box(title: &str, text: &str) {
    let (title, text) = (wide(title), wide(text));
    // SAFETY: two NUL-terminated strings that outlive the call; no owner window.
    unsafe { MessageBoxW(ptr::null_mut(), text.as_ptr(), title.as_ptr(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND) };
}
