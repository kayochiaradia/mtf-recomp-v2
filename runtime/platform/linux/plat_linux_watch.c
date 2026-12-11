// platform.h on Linux: watched pages (plat_watch_begin). doc: docs/dev/reference/nvn-objects.md#the-probe
//
// While a watch is open its own SIGSEGV and SIGTRAP handlers stand in front of the runtime's (plat_linux.c), which
// get every fault the watch does not claim. A fault on a watched page is reported, the page opened read-write and the
// trap flag set in the saved context, so the instruction runs once; the SIGTRAP after it closes the page again and
// clears the flag. Written for mtf-recomp-v2.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // REG_EFL, REG_ERR; also set by tools/build/build.py
#endif
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>

#include "../platform.h"

#define TRAP_FLAG 0x100
#define MAX_OPEN 8   // pages one instruction may touch (a string move across a page and its source)

static PlatWatchFn g_fn;
static void *g_ctx;
static int g_open_watch;
static struct sigaction g_old_segv, g_old_trap;
static struct { uint64_t page; int prot; } g_open[MAX_OPEN];
static int g_nopen;

static int unix_prot(int prot) {
    return prot == PLAT_PROT_RW ? PROT_READ | PROT_WRITE : prot == PLAT_PROT_READ ? PROT_READ : PROT_NONE;
}

static void pass_on(const struct sigaction *old, int sig, siginfo_t *si, void *uc) {
    if (old->sa_flags & SA_SIGINFO && old->sa_sigaction) {
        old->sa_sigaction(sig, si, uc);
        return;
    }
    if (old->sa_handler != SIG_DFL && old->sa_handler != SIG_IGN) {
        old->sa_handler(sig);
        return;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void on_segv(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_;
    uint64_t addr = (uint64_t)(uintptr_t)si->si_addr;
    int prot = g_nopen < MAX_OPEN ? g_fn(g_ctx, addr, (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0) : -1;
    uint64_t page = addr & ~0xFFFull;
    if (prot < 0 || mprotect((void *)(uintptr_t)page, 0x1000, PROT_READ | PROT_WRITE)) {
        pass_on(&g_old_segv, sig, si, uc_);
        return;
    }
    g_open[g_nopen].page = page, g_open[g_nopen].prot = prot, g_nopen++;
    uc->uc_mcontext.gregs[REG_EFL] |= TRAP_FLAG;
}

static void on_trap(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_;
    if (!g_nopen) {
        pass_on(&g_old_trap, sig, si, uc_);
        return;
    }
    for (int i = 0; i < g_nopen; i++) mprotect((void *)(uintptr_t)g_open[i].page, 0x1000, unix_prot(g_open[i].prot));
    g_nopen = 0;
    uc->uc_mcontext.gregs[REG_EFL] &= ~TRAP_FLAG;
}

int plat_watch_begin(PlatWatchFn fn, void *ctx) {
    if (g_open_watch || !fn) return 0;
    g_fn = fn, g_ctx = ctx, g_nopen = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sa.sa_sigaction = on_segv;
    if (sigaction(SIGSEGV, &sa, &g_old_segv)) return 0;
    sa.sa_sigaction = on_trap;
    if (sigaction(SIGTRAP, &sa, &g_old_trap)) {
        sigaction(SIGSEGV, &g_old_segv, NULL);
        return 0;
    }
    g_open_watch = 1;
    return 1;
}

void plat_watch_end(void) {
    if (!g_open_watch) return;
    sigaction(SIGSEGV, &g_old_segv, NULL);
    sigaction(SIGTRAP, &g_old_trap, NULL);
    g_open_watch = 0;
    g_fn = NULL;
}
