// The host's rtld: what the console's runtime linker leaves for nn::ro, so that the SDK's own (lifted)
// nn::ro::LoadModule loads the game's NRO as it does on the console. doc: docs/dev/reference/nro-module.md#the-hosts-rtld
#pragma once
#include <stdint.h>

#include "loader/module.h"

// Before ldr_link: each startup module's RoModule object (in its .bss, at MOD0's module-object offset) filled the way
// this SDK's LoadModule fills one, and linked on the auto-load list in load order.
void rtld_prepare(const Module *mods, int n);

// After ldr_link: the SDK's nn::ro variables (g_pAutoLoadList, g_pManualLoadList, g_pRoDebugFlag,
// g_pLookupGlobalAutoFunctionPointer, g_pLookupGlobalManualFunctionPointer) point at rtld's lists, its debug flag,
// its LookupGlobalAuto and the slot where nn::ro::Initialize installs LookupGlobalManual. Registers host functions,
// so it runs before rt_dispatch_init.
void rtld_publish(const Module *mods, int n);

// A strong import that no startup module defines, at the relocation (m, got, addend): bound to a lazy-binding entry
// of its own that resolves the name when first called (startup modules, then the modules nn::ro loaded, through the
// slot), patches every slot bound to it and continues into the function; fatal, naming it, when nothing defines it.
// Returns the entry's guest address. Before rt_dispatch_init.
uint64_t rtld_lazy_entry(const Module *m, const char *name, uint64_t got, int64_t addend);
