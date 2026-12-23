// Guest crash reports: BRK and UDF instructions, svcBreak, unimplemented SVCs and host faults while a guest thread
// runs. The report names the thread, the guest registers with module-relative addresses and the frame-pointer chain
// (ARCHITECTURE.md section 8). doc: docs/dev/reference/kernel.md#crash-reports
#include <stdio.h>

#include "base/log.h"
#include "kern_int.h"
#include "memory/mem.h"

// frame chain: [x29] = caller's x29, [x29 + 8] = return address (AAPCS64)
static void frames(Cpu *c, const char *tag) {
    char a[256];
    uint64_t fp = c->x[29];
    rt_say("%s: lr %s", tag, rt_guest_name(c->x[30], a, sizeof a));
    for (int i = 0; i < 24 && fp && !(fp & 7) && mem_guest_ok(fp, 16, 0); i++) {
        uint64_t lr = ((const uint64_t *)(uintptr_t)fp)[1];
        rt_say("%s: frame %2d %s", tag, i, rt_guest_name(lr, a, sizeof a));
        uint64_t next = ((const uint64_t *)(uintptr_t)fp)[0];
        if (next <= fp) break;
        fp = next;
    }
}

void kern_crash_report(Cpu *c, const char *why) {
    RtThread *t = kern_thread_of(c);
    char a[256], b[256];
    rt_say("crash: %s on thread %#llx (core %d)", why, t ? (unsigned long long)t->id : 0ull, t ? t->cur_core : -1);
    rt_say("crash: last SVC %#x at %s; lr %s", t ? t->last_svc : 0, rt_guest_name(t ? t->last_pc : 0, a, sizeof a),
           rt_guest_name(c->x[30], b, sizeof b));
    for (int i = 0; i < 30; i += 3)
        rt_say("crash: x%-2d %016llx  x%-2d %016llx  x%-2d %016llx", i, (unsigned long long)c->x[i], i + 1,
               (unsigned long long)c->x[i + 1], i + 2, (unsigned long long)c->x[i + 2]);
    rt_say("crash: sp %016llx tpidr %016llx tpidrro %016llx", (unsigned long long)c->sp,
           (unsigned long long)c->tpidr, (unsigned long long)c->tpidrro);
    frames(c, "crash");
    kern_dump_threads();
}

// The calling guest thread's frames, for a service's report of a request it cannot answer.
void kern_backtrace(const char *tag) {
    RtThread *t = kern_self();
    if (t) frames(t->cpu, tag);
}

void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) {
    char where[256];
    rt_say("crash: BRK #%#x at %s", imm, rt_guest_name(pc, where, sizeof where));
    kern_crash_report(c, "BRK instruction");
    kern_exit_process(76, "a guest BRK instruction (the console raises a breakpoint exception)");
}

void rt_udf(Cpu *c, uint64_t pc) {
    char where[256];
    uint32_t w = mem_guest_ok(pc, 4, 0) ? *(const uint32_t *)(uintptr_t)pc : 0;
    rt_say("crash: undefined instruction %#010x at %s", w, rt_guest_name(pc, where, sizeof where));
    kern_crash_report(c, "undefined instruction");
    kern_exit_process(77, "a guest undefined instruction (the console raises an exception)");
}

// A host fault that the memory books could not turn into a lazy commit (platform.h's crash hook).
// doc: docs/dev/reference/kernel.md#crash-reports
void kern_fault_crash(const PlatFault *f) {
    static uint64_t reporting;   // atomic: the host thread whose report is being written
    uint64_t none = 0, self = plat_thread_id();
    if (!__atomic_compare_exchange_n(&reporting, &none, self, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        rt_say("crash: %s, a second fault %#x at host pc %#llx, address %#llx",
               none == self ? "inside the report" : "meanwhile", f->os_code, (unsigned long long)f->pc,
               (unsigned long long)f->addr);
        if (none != self) plat_sleep_ns(10000000000ull);   // the first report ends the process, unless it hangs
        log_flush();
        plat_exit(78);
    }
    RtThread *t = kern_self();
    rt_say("crash: host fault %#x at host pc %#llx, address %#llx (%s), thread %s", f->os_code,
           (unsigned long long)f->pc, (unsigned long long)f->addr, f->write ? "write" : "read",
           t ? "guest" : "host-only");
    if (t) {
        MemInfo mi;
        mem_query(f->addr, &mi);
        rt_say("crash: the address is in [%#llx, +%#llx) state %#x perm %u", (unsigned long long)mi.base,
               (unsigned long long)mi.size, mi.state, mi.perm);
        kern_crash_report(t->cpu, "host fault in guest code (on the console: a data abort)");
    }
    kern_exit_process(78, "a memory fault");
}
