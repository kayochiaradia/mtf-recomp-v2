// What the NVN driver probe's files share (nvn_probe.c, nvn_probe_table.c, nvn_probe_run.c): a view of sdk's
// image and the procedure table read from it. doc: docs/dev/reference/nvn-objects.md#the-probe
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "cpu.h"
#include "loader/module.h"

// A module's image as the table reading sees it: offset 0 is the module's start. rel has one byte per 8-byte word,
// 1 where a RELATIVE relocation is; the word there holds base + its addend (the loaded module: base is where it was
// loaded; a test's made-up image: 0), so an addend is the word minus base.
typedef struct {
    const uint8_t *img;
    uint64_t size, text_size, data_off;
    const uint8_t *rel;
    uint64_t base;
} NvnImage;

#define NVN_PROBE_MAX_PROCS 2048

typedef struct {
    int n;
    const char *names[NVN_PROBE_MAX_PROCS];   // into the image: each name without its "nvn"
    uint64_t offs[NVN_PROBE_MAX_PROCS];       // the procedure's offset in the module
    uint8_t pure[NVN_PROBE_MAX_PROCS];        // 0; 1 a pure accessor; 2 has calls, checked by a run
} NvnProbeTable;

// The driver's sorted name table and its pointer table, and each procedure's purity (tools/survey/nvn_driver.py's
// proc_table, pointer_table and is_pure, the same rules). 1 on success; 0 with why.
int nvn_probe_table(const NvnImage *im, NvnProbeTable *t, char *why, size_t cap);
// One procedure's purity alone (for the tests): every path from entry ends in a return without a call, an indirect
// branch, a system register, an SVC or BRK, or an address in the writable segments.
int nvn_probe_pure(const NvnImage *im, uint64_t entry);

// The item numbers nvnDeviceGetInteger is asked for (0 to NVN_PROBE_ITEMS - 1)
#define NVN_PROBE_ITEMS 0xB4
typedef struct {
    int32_t value;
    int nfields;          // device fields the driver read for it (0: a driver constant)
    uint32_t fields[8];
} NvnDevRow;

// The probe's own pages (a zeroed device object, an argument page, a result page: host memory, like the survey's
// made-up pages) and the watch over them, sdk's .data and .bss and every other module's writable segments. 1 on
// success; 0 with why. nvn_probe_pages_end ends the watch.
int nvn_probe_pages(const Module *sdk, char *why, size_t cap);
void nvn_probe_pages_end(void);
// Runs the five driver procedures the runtime hands out though they call other code over the survey's inputs, with
// every page outside their arguments, results and stack watched; sets their t->pure to 2 when they touched nothing
// else, 0 otherwise (each finding logged). Returns how many touched more than they may.
int nvn_probe_run_checks(Cpu *c, NvnProbeTable *t, const Module *sdk);
// nvnDeviceGetInteger for every item over a zeroed device whose pages are watched: rows[item]. An item that reads
// the device gets NVN1's value; one that reads it and has none fails (0 with why).
int nvn_probe_device_info(Cpu *c, const NvnProbeTable *t, const Module *sdk, NvnDevRow *rows, char *why, size_t cap);
