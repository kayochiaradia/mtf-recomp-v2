// The SDK functions this runtime replaces by name (core/loader/override.h), outside the NVN front end.
// doc: docs/dev/reference/loader.md#sdk-overrides
#pragma once
#include <stdint.h>

#include "loader/override.h"

extern const OvrEntry ov_nv_entries[], ov_vi_entries[];
extern const int ov_nv_count, ov_vi_count;

// Adds every table here to the registry (before the boot).
void sdk_overrides_register(void);
void ov_hid_trace_register(void);
void ov_resolution_layer(const Cpu *c);
uint32_t ov_resolution_query(const Cpu *c, uint32_t tier);

// nv::InitializeGraphics was called: the block it gave (ov_nv.c).
int ov_nv_booted(uint64_t *mem, uint64_t *size);
