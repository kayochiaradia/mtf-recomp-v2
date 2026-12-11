// The NVN2 front end, as the rest of the runtime sees it. doc: docs/dev/reference/nvn-objects.md
//
// The composition root (app/main.c) picks a back end (gfx_backend_set), registers the front end before the boot
// (its overrides and host procedures), and asks for the reports at exit.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "gfx_backend.h"

// nvnBootstrapLoader's override and the registrar of the procedures' host functions (core/loader/override.h).
void nvn_front_register(void);
// The host functions of the H and T procedures, registered in the host-function window. The boot's registrar runs it
// after reading the driver survey; the self-tests run it alone (no game: the D procedures then have no address).
void nvn_procs_register_hosts(void);
// End of the run: <log>-nvn.tsv (every procedure, kind, asked, host calls), notes, shaders, windows; the back end's
// finish.
void nvn_front_report(void);

// The front end's settings (slot-phase, nvn_pace.c): its applier and its copy, registered by the composition root
// before the settings file is read. doc: docs/dev/reference/frame-pipeline.md#pacing
void nvn_pace_settings(void);

// Called after each present (any window), with the frame count so far and the display time; the composition root
// ends a bounded run from here (--frames, --seconds). One hook.
void nvn_set_present_hook(void (*fn)(uint64_t frames, uint64_t display_ns));

// The host wrote size bytes of guest memory at addr outside NVN (runtime/video's pictures, through the hook the
// composition root sets): handed to the back end (host_write) when an NVN memory pool holds the range; any thread.
void nvn_host_wrote(uint64_t addr, uint64_t size);
void nvn_host_writes(uint64_t *to_backend, uint64_t *outside_pools);   // counts so far (report, tests)

// For tests and reports: the procedure table (nvn_names.inc order).
int nvn_proc_count(void);
const char *nvn_proc_name(int i);
char nvn_proc_kind(int i);        // 'D', 'H' or 'T'
uint64_t nvn_proc_calls(int i);   // calls of its host function (D: 0, the driver's code is not counted)
GuestFn nvn_proc_host(const char *name);   // the host function of an H or T procedure, NULL for D
uint64_t nvn_window_frames(void);
