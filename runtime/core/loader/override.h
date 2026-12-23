// The SDK-override registry (ARCHITECTURE.md section 4): host functions that replace an SDK name for every module,
// only where the SDK's own lifted code cannot run on a PC (the GPU driver, the display) or the host adds a step around
// it (the font engine). Each entry says why and which
// self-test checks it. doc: docs/dev/reference/loader.md#sdk-overrides
//
// The areas that own an override (sdk/override, gfx/nvn) add their tables before the boot; the boot binds them when
// the host-function window exists (ovr_bind), and both the startup linker (ldr_link) and rtld's LookupGlobalAuto,
// which relocates the NRO nn::ro loads, ask ovr_lookup first.
#pragma once
#include <stdint.h>

#include "cpu.h"

typedef struct {
    const char *symbol;   // the mangled name the game imports
    GuestFn fn;
    const char *why;      // why the lifted SDK function cannot run here
    const char *test;     // the self-test that checks it (runtime/tests/<file>.c)
} OvrEntry;

// Adds a table that lives for the run. Before the boot; fatal for a name already registered.
void ovr_add(const OvrEntry *entries, int n);

// A function an area runs at the boot, once the host-function window exists and before the dispatch table is built:
// for host functions it hands out at run time rather than binds by name (the NVN procs). Before the boot.
typedef void (*OvrRegistrar)(void);
void ovr_add_registrar(OvrRegistrar r);

// The boot (core/boot/boot.c): registers each entry's host function, then runs the registrars.
void ovr_bind(void);

// LdrOverride: the host function of name, 0 when no override has it. Counts the binds per entry.
uint64_t ovr_lookup(const char *name);
int ovr_has(const char *name);   // 1 when an override holds name (no bind counted)

int ovr_count(void);
const OvrEntry *ovr_entry(int i);
uint64_t ovr_binds(int i);   // imports bound to entry i so far
void ovr_report(void);       // every override, its binds, to the log
