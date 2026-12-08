// platform.h on Windows: the profiler's samples of the process's threads, and the modules loaded.
// doc: docs/dev/reference/profiler.md#how-a-thread-is-sampled
//
// After mkw-recomp runtime/core/diag/prof_win.c @ 97364a250b653bbfb0e747d75cedef3d0c3b2346 and totk-pc-recomp
// runtime/prof_win.c @ 3e8137f (both MIT; THIRD_PARTY_NOTICES.md): each thread is suspended in turn, its context read
// and the committed stack above its Rsp copied; it runs again before anything else happens, and the copy is unwound
// afterwards with the image's .pdata tables (RtlVirtualUnwind). A stopped thread may hold the heap's, the loader's or
// the unwinder's lock, so nothing between SuspendThread and ResumeThread allocates, logs or looks up a function table.
// A thread whose cycle count barely moved since its previous sample is not stopped (mkw's MKW_PROFILE_SLOW rule):
// stopping a waiting thread costs it nothing useful and most of a game's threads wait most of the time. Reorganised:
// only the operating system's part is here; rounds, windows, the file and the names are runtime/core/base/prof.c's.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>

#include "../platform.h"
#include "plat_win32_int.h"

enum {
    MAX_THREADS = 1024,
    STK_COPY = 128 << 10,    // stack bytes copied per sample: lifted code nests one C frame per guest call
    STK_SLACK = 64 << 10,    // zeros after the copy: a frame reaching past it reads zeros, and a zero Rip ends it
};
// Fewer cycles than this since the previous stop is a thread that kept waiting. Stopping a waiting thread runs a
// kernel APC on it that counts cycles of its own (mkw-recomp measured equal counts never come, 27/11/2026); the
// profiler's self-test logs the counts it sees on a waiting thread. 200,000 cycles is 40-80 us at 2.5-5 GHz.
#define IDLE_CYCLES 200000ull
#define REFRESH_NS 50000000ull   // the thread list is read again every 50 ms (refresh)

typedef struct {
    DWORD id;
    HANDLE h;
    ULONG64 cycles;   // at the end of its previous stop
    uintptr_t stk_lo, stk_hi;   // the committed stack region its Rsp was in last time
    uint32_t depth, cut;
    uint64_t pcs[PLAT_SAMPLE_DEPTH];
} Slot;

struct PlatSampler {
    Slot *t, *next;
    int n;
    uint64_t refresh_at;
    uint8_t *copy;   // STK_COPY + STK_SLACK, the slack never written
    CONTEXT *ctx;    // 16-byte aligned (inside copy's allocation would do too: kept apart for clarity)
};

PlatSampler *plat_sampler_open(char *why, size_t cap) {
    PlatSampler *s = calloc(1, sizeof *s);
    if (s) {
        s->t = calloc(MAX_THREADS, sizeof *s->t);
        s->next = calloc(MAX_THREADS, sizeof *s->next);
        s->copy = VirtualAlloc(NULL, STK_COPY + STK_SLACK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        s->ctx = _aligned_malloc(sizeof(CONTEXT), 16);
    }
    if (!s || !s->t || !s->next || !s->copy || !s->ctx) {
        snprintf(why, cap, "out of memory for the sampler's tables (%u KiB)", (unsigned)(STK_COPY + STK_SLACK) >> 10);
        plat_sampler_close(s);
        return NULL;
    }
    return s;
}

void plat_sampler_close(PlatSampler *s) {
    if (!s) return;
    for (int i = 0; s->t && i < s->n; i++)
        if (s->t[i].h) CloseHandle(s->t[i].h);
    if (s->copy) VirtualFree(s->copy, 0, MEM_RELEASE);
    _aligned_free(s->ctx);
    free(s->t);
    free(s->next);
    free(s);
}

// NtGetNextThread (ntdll since Windows Vista; not in the SDK's headers) walks this process's threads alone, a handle
// each. The system-wide snapshot (CreateToolhelp32Snapshot) took 30-45 ms on a desktop with many processes open (the
// profiler's self-test, 2026-12-08): every 50 ms, that was most of the sampler's time. The snapshot stays as the way
// when ntdll lacks the call.
typedef LONG(NTAPI *NextThreadFn)(HANDLE process, HANDLE thread, ACCESS_MASK access, ULONG attributes, ULONG flags,
                                  PHANDLE next);
#define ACCESS (THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION)

// The slot of a thread seen before is kept (its handle, cycles and last chain); a new thread gets one with h, or a
// handle opened here when h is NULL. Returns 1 when h went into a new slot (the caller must not close it).
static int keep(PlatSampler *s, int *n, DWORD id, HANDLE h) {
    for (int i = 0; i < s->n; i++)
        if (s->t[i].id == id && s->t[i].h) {
            s->next[(*n)++] = s->t[i];
            s->t[i].h = NULL;
            return 0;
        }
    if (!h && !(h = OpenThread(ACCESS, FALSE, id))) return 0;   // not ours to open: left out
    s->next[(*n)++] = (Slot){.id = id, .h = h};
    return 1;
}

// The process's threads now but the caller (it would stop itself for ever): a thread seen before keeps its slot, a
// new one gets a slot, a gone one is closed.
static void refresh(PlatSampler *s) {
    static NextThreadFn next_thread;
    static int looked;
    if (!looked) {
        looked = 1;
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        next_thread = nt ? (NextThreadFn)(void *)GetProcAddress(nt, "NtGetNextThread") : NULL;
    }
    DWORD self = GetCurrentThreadId();
    int n = 0;
    if (next_thread) {
        HANDLE cur = NULL, nx;
        int owned = 0;   // cur went into a slot: the walk goes on from it, and it is not closed
        while (n < MAX_THREADS && next_thread(GetCurrentProcess(), cur, ACCESS, 0, 0, &nx) >= 0) {
            if (cur && !owned) CloseHandle(cur);
            cur = nx;
            DWORD id = GetThreadId(nx);
            owned = id && id != self && keep(s, &n, id, nx);
        }
        if (cur && !owned) CloseHandle(cur);
    } else {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return;
        DWORD pid = GetCurrentProcessId();
        THREADENTRY32 te = {.dwSize = sizeof te};
        for (BOOL ok = Thread32First(snap, &te); ok && n < MAX_THREADS; ok = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) keep(s, &n, te.th32ThreadID, NULL);
        CloseHandle(snap);
    }
    for (int i = 0; i < s->n; i++)
        if (s->t[i].h) CloseHandle(s->t[i].h);   // ended since the last refresh
    Slot *swap = s->t;
    s->t = s->next, s->next = swap, s->n = n;
}

// Unwinds the stack copied to s->copy from the real address lo (n bytes) and writes the callers after pcs[0]. Registers
// that point into the copied range are moved into the copy at each frame, so a frame-pointer function unwinds inside
// it; a frame register left outside the copy ends the chain (unwinding through it read whatever it pointed at: an
// access violation in ntdll, mkw-recomp 06/11/2026). Returns the depth; *cut when it stopped before the first frame.
static uint32_t unwind_copy(PlatSampler *s, uintptr_t lo, size_t n, uint64_t *pcs, uint32_t *cut) {
    CONTEXT *c = s->ctx;
    uintptr_t buf = (uintptr_t)s->copy, end = buf + n;
    // Rax..R15 in CONTEXT order: the frame register of an UNWIND_INFO (byte 3, low nibble) indexes this table
    DWORD64 *regs[] = {&c->Rax, &c->Rcx, &c->Rdx, &c->Rbx, &c->Rsp, &c->Rbp, &c->Rsi, &c->Rdi,
                       &c->R8,  &c->R9,  &c->R10, &c->R11, &c->R12, &c->R13, &c->R14, &c->R15};
    c->Rsp = c->Rsp - lo + buf;
    uint32_t d = 0;
    *cut = 0;
    while (c->Rip) {
        if (d == PLAT_SAMPLE_DEPTH || c->Rsp < buf || c->Rsp + 8 > end) {
            *cut = 1;
            break;
        }
        for (unsigned i = 0; i < sizeof regs / sizeof *regs; i++)
            if (*regs[i] >= lo && *regs[i] < lo + n) *regs[i] = *regs[i] - lo + buf;
        pcs[d++] = c->Rip;
        DWORD64 base;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c->Rip, &base, NULL);
        if (f) {
            unsigned fr = *(const uint8_t *)(base + f->UnwindData + 3) & 15;
            if (fr && (*regs[fr] < buf || *regs[fr] >= end)) {
                *cut = 1;
                break;
            }
            void *hd;
            DWORD64 est;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c->Rip, f, c, &hd, &est, NULL);
        } else {   // a leaf function (no unwind data): the return address is on top
            c->Rip = *(DWORD64 *)c->Rsp;
            c->Rsp += 8;
        }
    }
    return d ? d : 1;
}

// One thread: 1 with out filled, 0 when it could not be read (it ended). check_exit: also ask whether a waiting thread
// has ended (once per refresh: an ended thread's cycles stand still, so it looks like a waiting one until then).
static int sample_one(PlatSampler *s, Slot *t, double ns_per_cycle, int check_exit, PlatSample *out) {
    ULONG64 cyc = 0;
    int have = QueryThreadCycleTime(t->h, &cyc);
    out->id = t->id;
    out->cpu_ns = have ? (uint64_t)((double)cyc * ns_per_cycle) : 0;
    if (have && t->depth && cyc - t->cycles < IDLE_CYCLES) {
        DWORD code = 0;
        if (check_exit && GetExitCodeThread(t->h, &code) && code != STILL_ACTIVE) {
            t->depth = 0;   // repeated no more
            return 0;
        }
        out->flags = PLAT_SAMPLE_IDLE | (t->cut ? PLAT_SAMPLE_CUT : 0);
        out->depth = t->depth;
        memcpy(out->pcs, t->pcs, t->depth * sizeof *t->pcs);
        return 1;   // t->cycles stays: a thread that runs a little each round is stopped once the sum is worth it
    }
    CONTEXT *c = s->ctx;
    c->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (SuspendThread(t->h) == (DWORD)-1) return 0;
    BOOL ok = GetThreadContext(t->h, c);   // returns once the thread has stopped in user mode
    size_t n = 0;
    MEMORY_BASIC_INFORMATION mb;
    // A thread stopped between its `sub rsp` and the stack probe has Rsp in the guard page: reading it would fault.
    // The committed stack found last time is asked again only when Rsp left it (a stack is never decommitted while
    // its thread runs: it only grows down past its guard page).
    if (ok && (c->Rsp < t->stk_lo || c->Rsp >= t->stk_hi)) {
        t->stk_lo = t->stk_hi = 0;
        if (VirtualQuery((void *)c->Rsp, &mb, sizeof mb) && mb.State == MEM_COMMIT &&
            !(mb.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
            t->stk_lo = (uintptr_t)mb.BaseAddress, t->stk_hi = (uintptr_t)mb.BaseAddress + mb.RegionSize;
    }
    if (ok && c->Rsp >= t->stk_lo && c->Rsp < t->stk_hi) {
        n = t->stk_hi - c->Rsp;   // the committed stack above Rsp
        if (n > STK_COPY) n = STK_COPY;
        memcpy(s->copy, (void *)c->Rsp, n);
    }
    ResumeThread(t->h);
    QueryThreadCycleTime(t->h, &t->cycles);
    if (!ok) return 0;
    t->pcs[0] = c->Rip;
    if (n) {
        t->depth = unwind_copy(s, c->Rsp, n, t->pcs, &t->cut);
    } else {
        t->depth = 1, t->cut = 1;
    }
    out->flags = t->cut ? PLAT_SAMPLE_CUT : 0;
    out->depth = t->depth;
    memcpy(out->pcs, t->pcs, t->depth * sizeof *t->pcs);
    return 1;
}

int plat_sampler_round(PlatSampler *s, PlatSampleFn fn, void *ctx) {
    uint64_t now = plat_now_ns();
    int refreshed = now >= s->refresh_at;
    if (refreshed) {
        refresh(s);
        s->refresh_at = now + REFRESH_NS;
    }
    double per = plat_win32_ns_per_cycle();
    static PlatSample out;   // one sampler thread per process (prof.c)
    int visited = 0;
    for (int i = 0; i < s->n; i++) {
        if (!s->t[i].h || !sample_one(s, &s->t[i], per, refreshed, &out)) continue;
        fn(ctx, &out);
        visited++;
    }
    return visited;
}

int plat_modules(PlatModuleFn fn, void *ctx) {
    HMODULE mods[1024];
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return 0;
    int n = 0;
    for (DWORD i = 0; i < need / sizeof *mods && i < 1024; i++) {
        MODULEINFO mi;
        wchar_t w[MAX_PATH];
        char path[MAX_PATH * 3];
        if (!K32GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi) ||
            !GetModuleFileNameW(mods[i], w, MAX_PATH) ||
            !WideCharToMultiByte(CP_UTF8, 0, w, -1, path, sizeof path, NULL, NULL))
            continue;
        fn(ctx, (uint64_t)(uintptr_t)mi.lpBaseOfDll, mi.SizeOfImage, path);
        n++;
    }
    return n;
}
