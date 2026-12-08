// The run's watchdog (watchdog.c): a time limit for the whole run when one is asked (--timeout, for tests and measuring
// tools), and a hang detector for every run (--hang: no frame presented for that long). Either writes each guest
// thread's state to the log and ends the run with exit code 3. doc: docs/dev/reference/build.md#the-watchdog
#pragma once
#include <stdint.h>

// The thread "watchdog", started once by main.c after the log is open: timeout_s 0 is no limit on the run's length,
// hang_s 0 no hang detection.
void watchdog_start(uint64_t timeout_s, uint64_t hang_s);
// A frame was presented (the game's present, main.c's hook; any thread, lock-free).
void watchdog_presented(void);

// ---- the hang rule, pure (the self-tests step it by hand). Times are plat_now_ns.
#define WATCHDOG_POLL_NS 1000000000ull   // the thread looks once a second
#define WATCHDOG_GAP_NS 5000000000ull    // looks further apart than this: the computer slept or the process was stopped
typedef struct {
    uint64_t presents;   // the count at the last look
    uint64_t last_ns;    // the last look (0: none yet)
    uint64_t quiet_ns;   // time without a new present since the last one, as counted below
    int armed;           // a frame was presented: the game draws, so a stop means something
} WatchHang;
// One look: 1 when the run hangs. Quiet time grows by the time since the last look, except before the first present,
// while the settings menu is open (it holds the game) and across a gap longer than WATCHDOG_GAP_NS (no thread ran: the
// computer was asleep or the process stopped in a debugger); a new present sets it back to 0. hang_ns 0: never.
int watchdog_hang_step(WatchHang *h, uint64_t now_ns, uint64_t presents, int menu_open, uint64_t hang_ns);
