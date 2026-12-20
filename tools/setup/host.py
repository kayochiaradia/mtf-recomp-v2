"""What the step runner needs from the operating system, in one place: a child process whose whole tree can be
stopped, the cancel signals, a lock on the installation, free memory, and whether a program file is in use.

Why: the rest of tools/setup is the same on Windows and Linux; every system-specific call lives here (Windows: a Job
Object per step, through ctypes; POSIX: a process group per step). Standard library only.
doc: docs/dev/reference/setup-steps.md#stopping-and-resuming

Usage: proc = start(cmd, cwd=..., env=..., stdout=PIPE, stderr=PIPE); proc.kill_tree(); with Lock(path): ...
"""

from __future__ import annotations

import errno
import os
import signal
import subprocess
import sys
from pathlib import Path

WINDOWS = os.name == "nt"

if WINDOWS:
    import ctypes
    import msvcrt
    from ctypes import wintypes

    _k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    class _IoCounters(ctypes.Structure):
        _fields_ = [(n, ctypes.c_ulonglong) for n in ("r_ops", "w_ops", "o_ops", "r_bytes", "w_bytes", "o_bytes")]

    class _BasicLimits(ctypes.Structure):
        _fields_ = [("user_time", ctypes.c_longlong), ("job_user_time", ctypes.c_longlong),
                    ("flags", wintypes.DWORD), ("min_ws", ctypes.c_size_t), ("max_ws", ctypes.c_size_t),
                    ("active", wintypes.DWORD), ("affinity", ctypes.c_size_t), ("priority", wintypes.DWORD),
                    ("scheduling", wintypes.DWORD)]  # fmt: skip

    class _ExtendedLimits(ctypes.Structure):
        _fields_ = [("basic", _BasicLimits), ("io", _IoCounters), ("process_memory", ctypes.c_size_t),
                    ("job_memory", ctypes.c_size_t), ("peak_process_memory", ctypes.c_size_t),
                    ("peak_job_memory", ctypes.c_size_t)]  # fmt: skip

    class _MemoryStatus(ctypes.Structure):
        _fields_ = [("length", wintypes.DWORD), ("load", wintypes.DWORD), ("total", ctypes.c_ulonglong),
                    ("avail", ctypes.c_ulonglong), ("total_page", ctypes.c_ulonglong),
                    ("avail_page", ctypes.c_ulonglong), ("total_virtual", ctypes.c_ulonglong),
                    ("avail_virtual", ctypes.c_ulonglong), ("avail_extended", ctypes.c_ulonglong)]  # fmt: skip

    _k32.CreateJobObjectW.restype = wintypes.HANDLE
    _k32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
    _k32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    _k32.QueryInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD,
                                               ctypes.c_void_p]  # fmt: skip
    _k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    _k32.TerminateJobObject.argtypes = [wintypes.HANDLE, wintypes.UINT]
    _k32.CloseHandle.argtypes = [wintypes.HANDLE]
    _ntdll = ctypes.WinDLL("ntdll")
    _ntdll.NtResumeProcess.argtypes = [wintypes.HANDLE]
    _ntdll.NtResumeProcess.restype = ctypes.c_long
    _EXTENDED_LIMITS = 9               # JobObjectExtendedLimitInformation
    _CPU_RATE = 15                    # JobObjectCpuRateControlInformation
    _HARD_CAP = 0x1 | 0x4             # ENABLE | HARD_CAP
    _KILL_ON_JOB_CLOSE = 0x2000        # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    CREATE_NEW_PROCESS_GROUP = 0x200   # the child does not get the console's Ctrl+C; the runner decides
    CREATE_SUSPENDED = 0x4             # in the job before it runs: nothing it starts can escape it


class Proc:
    """A started child and its whole tree (everything it starts, and what they start)."""

    def __init__(self, popen: subprocess.Popen, job: int | None):
        self.popen = popen
        self._job = job

    @property
    def pid(self) -> int:
        return self.popen.pid

    def kill_tree(self) -> None:
        """Stops the child and everything it started; returns once the child itself has ended."""
        if WINDOWS:
            if self._job:
                _k32.TerminateJobObject(self._job, 1)
            else:
                self.popen.kill()
        else:
            try:
                os.killpg(self.popen.pid, signal.SIGTERM)
                try:
                    self.popen.wait(5)
                except subprocess.TimeoutExpired:
                    pass
                os.killpg(self.popen.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        try:
            self.popen.wait(30)
        except subprocess.TimeoutExpired:
            pass

    def peak_memory(self) -> dict[str, int]:
        """Windows: the largest commit one process of the tree reached and the whole tree's at its largest, in bytes
        ({"process": ..., "tree": ...}); empty elsewhere."""
        if not (WINDOWS and self._job):
            return {}
        info = _ExtendedLimits()
        ok = _k32.QueryInformationJobObject(self._job, _EXTENDED_LIMITS, ctypes.byref(info), ctypes.sizeof(info),
                                            None)  # fmt: skip
        return {"process": int(info.peak_process_memory), "tree": int(info.peak_job_memory)} if ok else {}

    def close(self) -> None:
        if WINDOWS and self._job:
            _k32.CloseHandle(self._job)   # KILL_ON_JOB_CLOSE: whatever is left of the tree ends here
            self._job = None


# doc: docs/dev/reference/setup-steps.md#stopping-and-resuming
def start(cmd: list[str], **kw) -> Proc:
    """Popen(cmd, **kw) in a tree of its own: a kill-on-close job (Windows), or a new process group
    in the runner's session (POSIX; the child asks to die with its parent: die_with_parent)."""
    if WINDOWS:
        job = _k32.CreateJobObjectW(None, None)
        if job:
            info = _ExtendedLimits()
            info.basic.flags = _KILL_ON_JOB_CLOSE
            _k32.SetInformationJobObject(job, _EXTENDED_LIMITS, ctypes.byref(info), ctypes.sizeof(info))
            # The linker and the Vulkan driver may create more threads than requested. Limit their aggregate
            # time too. Nested or restricted jobs can refuse a CPU rate. Keep cancellation independent of it.
            rate = (wintypes.DWORD * 2)(_HARD_CAP, 7500)
            _k32.SetInformationJobObject(job, _CPU_RATE, ctypes.byref(rate), ctypes.sizeof(rate))
        # Started suspended and put in the job before it runs: a child that starts its own child at once (a venv's
        # python.exe is a launcher that starts the real interpreter) would otherwise put that one outside the job.
        flags = CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED | subprocess.BELOW_NORMAL_PRIORITY_CLASS
        p = subprocess.Popen(cmd, creationflags=flags, **kw)
        handle = int(p._handle)  # noqa: SLF001 - Popen keeps the process handle
        if job and not _k32.AssignProcessToJobObject(job, handle):
            _k32.CloseHandle(job)
            job = None
        _ntdll.NtResumeProcess(handle)
        return Proc(p, job)
    return Proc(subprocess.Popen(cmd, process_group=0, **kw), None)


def lower_priority() -> None:
    """Only the step and its descendants. The UI and the game launched after Setup keep their priority."""
    if not WINDOWS:
        try:
            os.nice(10)
        except OSError:
            pass


def die_with_parent() -> None:
    """Called first by a step's child: on Linux it ends when the runner ends, even killed (PR_SET_PDEATHSIG). Windows
    needs nothing (the runner's Job Object ends it)."""
    if not sys.platform.startswith("linux"):
        return
    import ctypes as c

    try:
        c.CDLL(None).prctl(1, signal.SIGTERM, 0, 0, 0)   # PR_SET_PDEATHSIG
    except (OSError, AttributeError):
        return
    if os.getppid() == 1:   # the runner ended before the call
        os._exit(1)


def cancel_signals() -> list[int]:
    """The signals that cancel a run: Ctrl+C everywhere, Ctrl+Break on Windows, SIGTERM on POSIX."""
    out = [signal.SIGINT]
    out.append(signal.SIGBREAK if WINDOWS else signal.SIGTERM)  # type: ignore[attr-defined]
    return out


class Lock:
    """An exclusive lock on a file, held while the object lives; the system releases it when the process ends, so
    a killed run never leaves a stale lock. busy() is True when another process holds it."""

    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self._fd = os.open(path, os.O_RDWR | os.O_CREAT, 0o644)
        self.held = False
        try:
            if WINDOWS:
                msvcrt.locking(self._fd, msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(self._fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.held = True
        except OSError:
            os.close(self._fd)
            self._fd = -1

    def release(self) -> None:
        if self._fd >= 0:
            if WINDOWS and self.held:
                os.lseek(self._fd, 0, 0)
                msvcrt.locking(self._fd, msvcrt.LK_UNLCK, 1)
            os.close(self._fd)
            self._fd = -1
            self.held = False


def available_memory() -> int | None:
    """Bytes free for new work, also bounded by available commit on Windows. None if unknown."""
    if WINDOWS:
        st = _MemoryStatus()
        st.length = ctypes.sizeof(st)
        return min(st.avail, st.avail_page) if _k32.GlobalMemoryStatusEx(ctypes.byref(st)) else None
    try:
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemAvailable:"):
                return int(line.split()[1]) * 1024
    except OSError:
        pass
    return None


def program_in_use(path: Path) -> bool:
    """True when the program file is running (Windows refuses to open a running image for writing; Linux says
    ETXTBSY). Opened for writing and closed at once: nothing is written."""
    if not path.is_file():
        return False
    try:
        with open(path, "r+b"):
            return False
    except PermissionError:
        return True
    except OSError as e:
        return e.errno == errno.ETXTBSY
