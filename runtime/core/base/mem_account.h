// The memory account: one place every allocator of the runtime reports to, by row, for host RAM and GPU memory, and
// the report that sets the rows beside what the system says. doc: docs/dev/reference/memory-budget.md
//
// The idea is mkw-recomp's and Longshot's `mem_account` (one sum per pool of the renderer next to the driver's count,
// the difference shown as unaccounted); written anew here, and widened to host RAM: every committed region of the
// process is given to a row by its address, so nothing is left out by construction and what no row claims is shown as
// such, with its largest allocations.
#pragma once
#include <stdint.h>

// A row belongs to a group: MA_HOST (host RAM) or a GPU memory heap's index (0..MA_HEAPS-1).
enum { MA_HOST = -1, MA_HEAPS = 16 };
typedef int MaRow;   // 0: none (every call accepts it and does nothing)

// The row of that name in a group, made on first use. part_of: the name of the row of the same group this one is a
// part of (shown under it, not added to the group's sum), or NULL. In MA_HOST, the part_of MA_OTHER is the bucket of
// private memory no address range claims (malloc, the driver's): a counted row of the runtime's own heap use goes there.
#define MA_OTHER "other private memory"
MaRow ma_row(int group, const char *name, const char *part_of);
void ma_add(MaRow r, int64_t bytes);                              // a counted row: bytes taken (+) or given back (-)
void ma_set(MaRow r, uint64_t committed, uint64_t resident);      // a measured row, set from a probe
uint64_t ma_bytes(MaRow r);                                       // a row's committed bytes now
// MA_HOST only: [base, base+size) of the address space belongs to row r. The report measures the committed and the
// resident bytes of every such range (a range must hold whole allocations: a reservation, a thread's stack).
void ma_range(MaRow r, uint64_t base, uint64_t size);
void ma_range_gone(uint64_t base);
// fn runs at the start of every report, to ma_set the rows a module measures instead of counting.
void ma_probe(void (*fn)(void));
// What the graphics device says of its memory heaps (VK_EXT_memory_budget): usage and budget are 0 when the driver
// does not tell. fn fills up to cap heaps and returns how many there are.
typedef struct { uint64_t size, usage, budget; int device_local; } MaHeap;
void ma_heaps(int (*fn)(MaHeap *out, int cap));
// The device-local heaps' usage by this process and their budget summed, as the driver tells them now (the
// performance monitor's VRAM line, read from any thread). 0 when no heap source is set or the driver does not tell.
int ma_gpu_memory(uint64_t *used, uint64_t *budget);

// Writes the account to the log (and a line per row to <log>-mem.tsv): `when` names the moment ("end", "45 s").
void ma_report(const char *when);
// A report every period_s seconds from a thread of its own (0: none). doc: docs/dev/reference/memory-budget.md#options
void ma_start(int period_s);
void ma_reset(void);   // every row, range and probe forgotten (the self-tests)
