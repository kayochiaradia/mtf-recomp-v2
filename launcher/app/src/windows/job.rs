//! The job that ties the game to the launcher: a job object that ends every process in it when its last handle
//! closes (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`), with the launcher itself put in it before the game starts. The game
//! is then born in the job (no moment outside it), so is the run it restarts from its settings menu, and if the
//! launcher is ended, Windows closes its handle and ends them. The launcher follows the job's processes to know when
//! the game, restarted or not, has really ended.
//! doc: docs/dev/reference/launcher.md#watching-the-game

use std::collections::HashSet;
use std::ffi::c_void;
use std::mem::{offset_of, size_of};
use std::ptr;

use windows_sys::Win32::System::JobObjects::{
    AssignProcessToJobObject, CreateJobObjectW, IsProcessInJob, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE,
    JOBOBJECT_BASIC_PROCESS_ID_LIST, JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JobObjectBasicProcessIdList,
    JobObjectExtendedLimitInformation, QueryInformationJobObject, SetInformationJobObject,
};
use windows_sys::Win32::System::Threading::{GetCurrentProcess, GetCurrentProcessId};

use super::handle::Handle;
use super::process::Process;

/// The most processes read from the job at once: the game and the run it restarts are two.
const LIST: usize = 64;

pub struct Job(Handle);

impl Job {
    /// The job, with the launcher in it; None when Windows refuses one (the game then runs outside any job: it
    /// outlives a launcher that is ended, and a restarted run is not followed).
    pub fn with_launcher() -> Option<Job> {
        // SAFETY: no security attributes and no name: an unnamed job; a failure is a null handle, refused by new.
        let job = Job(Handle::new(unsafe { CreateJobObjectW(ptr::null(), ptr::null()) })?);
        // SAFETY: GetCurrentProcess is a pseudo-handle that needs no closing; the job handle is valid.
        let assigned =
            job.kill_on_close(true) && unsafe { AssignProcessToJobObject(job.0.raw(), GetCurrentProcess()) } != 0;
        assigned.then_some(job)
    }

    /// Lifts the rule once the game has ended: the launcher is in the job too, and closing the job's last handle
    /// with the rule on would end the launcher itself as it exits, losing its exit code.
    pub fn release(&self) {
        self.kill_on_close(false);
    }

    fn kill_on_close(&self, on: bool) -> bool {
        let mut info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
        info.BasicLimitInformation.LimitFlags = if on { JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE } else { 0 };
        // SAFETY: info is a JOBOBJECT_EXTENDED_LIMIT_INFORMATION that lives across the call, of the size given, the
        // structure the class JobObjectExtendedLimitInformation names; the job handle is valid.
        let set = unsafe {
            SetInformationJobObject(
                self.0.raw(),
                JobObjectExtendedLimitInformation,
                (&raw const info).cast::<c_void>(),
                size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32,
            )
        };
        set != 0
    }

    /// The ids of the job's processes but the launcher's and those in `done`.
    pub fn others(&self, done: &HashSet<u32>) -> Vec<u32> {
        let head = offset_of!(JOBOBJECT_BASIC_PROCESS_ID_LIST, ProcessIdList) / size_of::<usize>();
        let mut buf = vec![0usize; head + LIST];
        // SAFETY: buf is usize-aligned (as the structure is) and as long as the size given; Windows writes the
        // structure's two counts and up to LIST ids into it. A list longer than LIST fails with ERROR_MORE_DATA after
        // filling what fits, which is read below all the same.
        unsafe {
            QueryInformationJobObject(
                self.0.raw(),
                JobObjectBasicProcessIdList,
                buf.as_mut_ptr().cast::<c_void>(),
                (buf.len() * size_of::<usize>()) as u32,
                ptr::null_mut(),
            )
        };
        // SAFETY: the buffer begins with the structure's header, written above (zero when the call failed).
        let listed = unsafe { (*buf.as_ptr().cast::<JOBOBJECT_BASIC_PROCESS_ID_LIST>()).NumberOfProcessIdsInList };
        // SAFETY: a plain call that returns this process's id.
        let me = unsafe { GetCurrentProcessId() };
        buf[head..head + (listed as usize).min(LIST)]
            .iter()
            .map(|&id| id as u32)
            .filter(|id| *id != me && !done.contains(id))
            .collect()
    }

    /// Whether `p` is in this job (a process id can be reused once its process has ended).
    pub fn holds(&self, p: &Process) -> bool {
        let mut inside = 0;
        // SAFETY: both handles are valid for the call (the process one opened with query rights); the answer is
        // written to a local.
        let ok = unsafe { IsProcessInJob(p.raw(), self.0.raw(), &mut inside) };
        ok != 0 && inside != 0
    }
}
