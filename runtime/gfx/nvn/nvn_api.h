// The NVN2 front end's own interface: what its files share. Not for the rest of the runtime (gfx_backend.h and
// nvn_front.h are). doc: docs/dev/reference/nvn-objects.md
//
// A host procedure is `NVN_HOST(nvnName) { ... }`: one function per NVN entry point, `nvn_h_nvnName(Cpu *c)`, that
// reads its arguments with cpu/abi.h. nvn_procs.c wraps each one (call count) and hands its guest address to the game.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "base/log.h"
#include "dispatch.h"
#include "hostfn.h"
#include "kernel/kernel.h"
#include "nvn.h"
#include "platform/platform.h"

#define NVN_HOST(name) void nvn_h_##name(Cpu *c)

// NVNboolean is one byte: only the low byte of the register is the guest's value.
static inline int nvn_arg_bool(const Cpu *c, int i) { return (uint8_t)arg_x(c, i) != 0; }
static inline int32_t nvn_arg_i32(const Cpu *c, int i) { return (int32_t)arg_x(c, i); }

// A procedure that waits for the GPU or the display gives its virtual core up while it waits, as a console thread
// blocked in the driver does (docs/dev/reference/threads.md).
#define NVN_WAIT_BEGIN() kern_core_leave()
#define NVN_WAIT_END() kern_core_enter()

// Fatal with the procedure's name: a call the console's driver would also refuse (an object that was never
// initialized, an argument out of range) or a path not implemented here.
void nvn_fail(const char *proc, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
// One log line per distinct (proc, what) for the first calls of something worth knowing; counts the rest.
void nvn_note(const char *proc, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void nvn_notes_report(void);   // every note and its count, in the log

// ---- the driver's own code (nvn_procs.c)
// The guest address of a driver procedure in sdk, from the survey (build/game/<v>/nvn/procs.tsv); fatal when absent.
uint64_t nvn_driver_proc(const char *name);
// nvnDeviceGetInteger's table (devinfo.tsv): 1 and *out set when the item exists.
int nvn_devinfo(int item, int32_t *out);

// ---- time: the GPU clock of this runtime is the host's monotonic nanoseconds since the run started
uint64_t nvn_now_ns(void);

// ---- GPU addresses (nvn_pool.c)
// A pool the game can reach from the CPU has GPU address = its memory's address; a CPU_NO_ACCESS pool gets one in a
// window nothing maps (NVN_GPU_WINDOW), so a CPU access through a GPU address faults as it would on the console.
#define NVN_GPU_WINDOW_BASE 0x8000000000ull
#define NVN_GPU_WINDOW_SIZE (64ull << 30)
// The host memory behind a GPU address and the bytes from there to the end of its pool (0: no pool holds it).
uint8_t *nvn_gpu_to_host(uint64_t gpu, uint64_t *avail);
// Successful address reuses on this thread (diagnostics and self-tests).
uint64_t nvn_gpu_reuses(void);
// The pool holding a GPU address: its serial, 0 when none.
uint64_t nvn_gpu_pool(uint64_t gpu);
uint64_t nvn_gpu_virtual_bytes(uint64_t gpu);
// The window's bytes in use by live pools, its high-water mark (bytes from its base ever handed out) and how many
// ranges of finalized pools were handed out again (nvn-objects.md#the-gpu-window).
void nvn_window_counts(uint64_t *in_use, uint64_t *high_water, uint64_t *reused);
// Copies n bytes to GPU address gpu, through the mappings of a virtual pool where it lies in one; fatal (naming proc)
// for bytes no pool or mapping holds.
void nvn_gpu_write(uint64_t gpu, const void *src, uint64_t n, const char *proc);
