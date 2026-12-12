//! Start a suspended child inside a kill-on-close job before it can launch any workers.
//! doc: docs/dev/reference/setup-program.md#runner-lifetime

use super::handle::Handle;
use std::os::windows::{io::AsRawHandle, process::CommandExt};
use std::process::{Child, Command};
use std::{io, mem, ptr};
use windows_sys::Win32::Foundation::HANDLE;
use windows_sys::Win32::System::JobObjects::*;
use windows_sys::Win32::System::Threading::{CREATE_NO_WINDOW, CREATE_SUSPENDED};

#[link(name = "ntdll")]
unsafe extern "system" {
    fn NtResumeProcess(process: HANDLE) -> i32;
}

pub struct Job(Handle);

impl Job {
    pub fn spawn(command: &mut Command) -> io::Result<(Child, Self)> {
        // SAFETY: an unnamed job with default security attributes takes two null pointers.
        let handle =
            Handle::new(unsafe { CreateJobObjectW(ptr::null(), ptr::null()) }).ok_or_else(io::Error::last_os_error)?;
        let job = Self(handle);
        let mut limits = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        // SAFETY: the owned job is open and limits is the class's exact structure, live throughout the call.
        if unsafe {
            SetInformationJobObject(
                job.0.raw(),
                JobObjectExtendedLimitInformation,
                (&raw const limits).cast(),
                mem::size_of_val(&limits) as u32,
            )
        } == 0
        {
            return Err(io::Error::last_os_error());
        }
        let mut child = command.creation_flags(CREATE_NO_WINDOW | CREATE_SUSPENDED).spawn()?;
        let process = child.as_raw_handle();
        // SAFETY: both handles are owned here and the child is still suspended.
        let assigned = unsafe { AssignProcessToJobObject(job.0.raw(), process) } != 0;
        // SAFETY: the process handle is open and belongs to the suspended child just assigned.
        if !assigned || unsafe { NtResumeProcess(process) } < 0 {
            let error = io::Error::last_os_error();
            child.kill()?;
            child.wait()?;
            return Err(error);
        }
        Ok((child, job))
    }

    pub fn kill(&self) -> io::Result<()> {
        // SAFETY: the live job handle owns this run's tree.
        if unsafe { TerminateJobObject(self.0.raw(), 124) } == 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
    }
}
