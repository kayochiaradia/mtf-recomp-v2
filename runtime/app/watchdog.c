// The run's watchdog. doc: docs/dev/reference/build.md#the-watchdog
//
// Two rules, checked once a second by the thread "watchdog":
// - --timeout N (0: none, the default): the whole run may last N seconds. Tests and measuring tools pass one, so a run
//   that never ends ends anyway; a player's run has none (plano-10 T9: the owner's session ended by itself after 4 h).
// - --hang N (default 120; 0: off): once the game has presented a frame, N seconds without another is a hang. The log
//   then gets the threads' states and the run ends instead of leaving a frozen window, and an automated run ends
//   without waiting for its time limit. Not counted: the time before the first frame (the boot draws nothing), the
//   time the settings menu is open (it holds the game) or the controller applet is in front (the game waits for the
//   player's answer) and a gap between two looks (the computer asleep, the process stopped in a debugger). A frozen game thread, a lost GPU that blocks the present, a deadlock: all stop the frames.
// Either ends the run with exit code 3. The threads' states need the kernel's lock, which a deadlocked thread may hold:
// they are written by a helper thread given DUMP_WAIT_NS; past it the run ends without them and without the end-of-run
// report (which needs the same lock), rather than hang in the watchdog too.
#include "watchdog.h"

#include <stdio.h>

#include "base/log.h"
#include "kernel/kernel.h"
#include "platform/platform.h"
#include "services/applet_controller.h"
#include "ui/ui_main.h"

#define DUMP_WAIT_NS 3000000000ull

static uint64_t g_presents;   // frames presented, counted by the present hook

void watchdog_presented(void) { __atomic_add_fetch(&g_presents, 1, __ATOMIC_RELAXED); }

// doc: docs/dev/reference/build.md#the-watchdog
int watchdog_hang_step(WatchHang *h, uint64_t now_ns, uint64_t presents, int menu_open, uint64_t hang_ns) {
    uint64_t dt = h->last_ns && now_ns > h->last_ns ? now_ns - h->last_ns : 0;
    h->last_ns = now_ns;
    if (presents != h->presents) {
        h->presents = presents, h->armed = 1, h->quiet_ns = 0;
        return 0;
    }
    if (!h->armed || menu_open || dt > WATCHDOG_GAP_NS) return 0;
    h->quiet_ns += dt;
    return hang_ns && h->quiet_ns >= hang_ns;
}

static uint64_t g_timeout_s, g_hang_s;
static int g_dumped;

static void dump_main(void *arg) {
    (void)arg;
    kern_dump_threads();
    __atomic_store_n(&g_dumped, 1, __ATOMIC_RELEASE);
}

static void end_run(const char *why) {
    PlatThread *t = plat_thread_start(dump_main, NULL, 1 << 20, "watchdog-dump");
    if (t) plat_thread_detach(t);
    uint64_t until = plat_now_ns() + DUMP_WAIT_NS;
    while (t && !__atomic_load_n(&g_dumped, __ATOMIC_ACQUIRE) && plat_now_ns() < until) plat_sleep_ns(10000000ull);
    if (!__atomic_load_n(&g_dumped, __ATOMIC_ACQUIRE)) {
        rt_say("watchdog: the threads' states could not be written within %llu s (the kernel's lock is held, by the "
               "stuck thread?): the run ends without them and without the end-of-run report",
               (unsigned long long)(DUMP_WAIT_NS / 1000000000ull));
        rt_say("kernel: process exit 3: %s", why);
        log_flush();
        plat_exit(3);
    }
    kern_exit_process(3, why);
}

static void watchdog_main(void *arg) {
    (void)arg;
    const uint64_t start = plat_now_ns(), timeout_ns = g_timeout_s * 1000000000ull, hang_ns = g_hang_s * 1000000000ull;
    WatchHang h = {0};
    for (;;) {
        plat_sleep_ns(WATCHDOG_POLL_NS);
        uint64_t now = plat_now_ns(), presents = __atomic_load_n(&g_presents, __ATOMIC_RELAXED);
        if (timeout_ns && now - start >= timeout_ns) {
            rt_say("watchdog: the run did not end within %llu s (--timeout); the threads:",
                   (unsigned long long)g_timeout_s);
            end_run("watchdog timeout");
        }
        if (watchdog_hang_step(&h, now, presents, ui_is_open() || applet_controller_active(), hang_ns)) {
            rt_say("watchdog: no frame presented for %llu s after frame %llu (--hang; the settings menu's time and the "
                   "computer's sleep not counted): the game is stuck; the threads:",
                   (unsigned long long)g_hang_s, (unsigned long long)presents);
            end_run("watchdog: hang");
        }
    }
}

void watchdog_start(uint64_t timeout_s, uint64_t hang_s) {
    g_timeout_s = timeout_s, g_hang_s = hang_s;
    if (!timeout_s && !hang_s) {
        rt_log("watchdog: off (--timeout 0, --hang 0): nothing ends a run that hangs");
        return;
    }
    PlatThread *t = plat_thread_start(watchdog_main, NULL, 1 << 20, "watchdog");
    if (!t) {
        rt_say("watchdog: no thread: a run that hangs is not ended");
        return;
    }
    plat_thread_detach(t);
    char limit[48] = "no limit on the run's length";
    if (timeout_s) snprintf(limit, sizeof limit, "the run ends at %llu s", (unsigned long long)timeout_s);
    char hang[64] = "no hang detection (--hang 0)";
    if (hang_s) snprintf(hang, sizeof hang, "a hang is %llu s without a frame", (unsigned long long)hang_s);
    rt_log("watchdog: %s (--timeout); %s", limit, hang);
}
