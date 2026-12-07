// Guest address -> host function lookup for indirect branches (rt_dispatch, declared in cpu.h): the contract between
// the generator's function tables (recomp/gen.py <mod>_table.c) and the runtime of a later phase.
//
// Adapted from mkw-recomp runtime/cpu/dispatch.h @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026
// Adrià; recomp/LICENSE.mkw-recomp), from totk-pc-recomp (MIT, recomp/LICENSE.totk-pc-recomp). Changes: the module
// list names the NRO slot (recomp/layout.py): a module whose code arrives at run time (the game's NRO, loaded by
// nn::ro) registers its table when it is loaded, inside the slot the layout reserved for it; the plugin override and
// host-function registry of mkw-recomp are left for the phase that needs them.
//
// One flat table covers every module's code range: slot (pc - lo) >> 2 holds the host function for a guest function
// start. Lookup is one range check and one load.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "cpu.h"

// A lifted module: its place in the guest layout and the generator's sorted function table.
typedef struct RtModule {
    const char *name;
    uint64_t base, size;      // guest image, or the reserved slot of an NRO (recomp/layout.py, layout.json)
    const uint64_t *addrs;    // <mod>_fn_addrs: guest function starts, strictly ascending
    const GuestFn *fns;       // <mod>_fn_ptrs: the lifted function for each start
    uint64_t count;           // <mod>_fn_count
} RtModule;

// Build the table from the modules (kept by pointer; they must outlive the process). Call it once, before any guest
// thread starts. Fatal on a malformed table: unsorted or duplicate starts, a start outside its module, overlapping
// modules.
void rt_dispatch_init(const RtModule *mods, int count);

// Add a module whose code is loaded at run time (the NRO): its slot must be one the layout reserved, its starts
// inside the slot. Fatal otherwise.
void rt_dispatch_add(const RtModule *mod);

// The host function for a guest address, or NULL when nothing is there. Does not run guest code.
GuestFn rt_dispatch_lookup(uint64_t pc);

// "0x7000001234 (main+0x1234)" for a guest address inside a module, else the bare address. Returns buf.
const char *rt_guest_name(uint64_t pc, char *buf, int size);

// Runtime fatal error: message to stderr, then exit.
void rt_fatal(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
// What rt_fatal does with the message before it exits (core installs one that logs and ends the process through the
// kernel, so the run's reports are written); it must not return.
void rt_set_fatal_hook(void (*fn)(const char *msg));
// Names a guest address for rt_guest_name: the symbol whose function holds addr and its start, or NULL (the loader's).
typedef const char *(*RtSymbolizer)(uint64_t addr, uint64_t *start);
void rt_set_symbolizer(RtSymbolizer fn);
