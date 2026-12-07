// Host functions callable from guest code: each gets a guest address in the host-function window, where an
// indirect call (rt_dispatch) finds it like a lifted function; and calls from host code into guest code.
// doc: docs/dev/reference/loader.md#host-functions
#pragma once
#include <stdint.h>

#include "dispatch.h"

// The window the addresses come from (core/memory's "hostfn" region); set once, before the first registration.
void rt_hostfn_window(uint64_t base, uint64_t size);
// Registers fn under name and returns its guest address. Only before rt_dispatch_init; fatal when the window is full.
uint64_t rt_hostfn_register(const char *name, GuestFn fn);
uint64_t rt_hostfn_find(const char *name);       // 0 when no host function has that name
const char *rt_hostfn_name(uint64_t addr);        // NULL outside the window
// The registered functions as one module, for rt_dispatch_init.
RtModule rt_hostfn_module(void);

// Calls the guest function at fn with up to 8 integer arguments (x0..x7) on c's guest thread; returns x0.
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...);
