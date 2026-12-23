// hid's shared memory: formatted as the console's hid does, then written entry by entry as npad.c samples.
// doc: docs/dev/reference/input.md#the-shared-memory
//
// The format is this SDK's own nn::hid::server::InitializeSharedMemoryFormat (sdk+0x659a80), read instruction by
// instruction: every lifo's capacity set to 17 (the input detector's 16 entries to 2), everything else zero. The npad
// layout is what the SDK's readers read: npad i at 0x9a00 + i * 0x5000 (NpadSharedMemoryAccessor::Attach,
// sdk+0x63fd14), its style set at +0, the colours at +8 and +0x14, the style lifos from +0x28 (0x350 bytes each:
// a 0x20-byte header {?, capacity, tail, count} and 17 entries of {u64 sequence, NpadCommonState}), the six-axis lifos
// from +0x1758 (0x708 bytes each: the header and 17 entries of {u64 sequence, SixAxisSensorState}; the offsets per
// style are nn::hid::detail::GetSixAxisSensorStates', sdk+0x642a20, and its reader's, sdk+0x643860), device type at
// +0x4188, system properties +0x4190, battery levels from +0x419c. A reader (GetNpadStates, sdk+0x640540) takes the
// entry at `tail` and the ones before it, retries while an entry's sequence is odd or changes under it, and wants the
// states' sampling numbers consecutive; so a write makes the sequence odd, writes the state, makes it even, then moves
// tail and count.
#include "hid_shmem.h"

#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "dispatch.h"
#include "memory/mem.h"
#include "platform/platform.h"

#define NPAD_BASE 0x9a00u
#define NPAD_STRIDE 0x5000u
#define LIFO_CAP 17
#define COMMON_ENTRY 0x30u   // u64 sequence + NpadCommonState (0x28)
#define SIX_AXIS_ENTRY 0x68u // u64 sequence + SixAxisSensorState (0x60)

// The style lifos of an npad, in the order the format lays them out: FullKey, Handheld, JoyDual, JoyLeft, JoyRight,
// Palma, SystemExt (NpadStyleTag bits 0, 1, 2, 3, 4, 5, 29).
static const uint32_t STYLE_LIFO[] = {0x28, 0x378, 0x6c8, 0xa18, 0xd68, 0x10b8, 0x1408};
static const uint32_t STYLE_BIT[] = {0, 1, 2, 3, 4, 5, 29};
#define NSTYLES 7
// The six-axis lifos: FullKey, Handheld, JoyDual left, JoyDual right, JoyLeft, JoyRight.
static const uint32_t SIX_AXIS_LIFO[] = {0x1758, 0x1e60, 0x2568, 0x2c70, 0x3378, 0x3a80};

static struct {
    PlatMutex lock;   // mem and the kernel's copy; taken after npad.c's, before the kernel's (kern_shmem_write)
    KObject *shm;
    uint8_t mem[HID_SHMEM_SIZE];   // what the shared memory holds
} g = {.lock = PLAT_MUTEX_INIT};

_Static_assert(sizeof(SixAxisState) == 0x60, "nn::hid::SixAxisSensorState");

static void put(uint32_t off, const void *v, uint32_t n) {   // g.lock held
    memcpy(g.mem + off, v, n);
    kern_shmem_write(g.shm, off, v, n);
}
static void put64(uint32_t off, uint64_t v) { put(off, &v, 8); }
static void put32(uint32_t off, uint32_t v) { put(off, &v, 4); }

// InitializeSharedMemoryFormat (sdk+0x659a80): the capacities; the rest stays zero.
static void format(void) {
    static const uint32_t TOP[] = {0x0, 0x400, 0x3400, 0x3800, 0x4c00, 0x4e00, 0x5000, 0x3e000, 0x3ba00};
    static const uint32_t NPAD_LIFOS[] = {0x28, 0x378, 0x6c8, 0xa18, 0xd68, 0x10b8, 0x1408, 0x1758, 0x1e60,
                                          0x2568, 0x2c70, 0x3378, 0x3a80, 0x4228};
    for (size_t i = 0; i < sizeof TOP / sizeof *TOP; i++) put64(TOP[i] + 8, LIFO_CAP);
    for (int n = 0; n < HID_NPADS; n++)
        for (size_t i = 0; i < sizeof NPAD_LIFOS / sizeof *NPAD_LIFOS; i++)
            put64(NPAD_BASE + n * NPAD_STRIDE + NPAD_LIFOS[i] + 8, LIFO_CAP);
    for (uint32_t e = 0; e < 16; e++) put64(0x5200 + e * 0x80 + 8, 2);   // the input detector
}

static void ensure(void) {   // g.lock held
    if (g.shm) return;
    g.shm = kern_shmem_new(HID_SHMEM_SIZE, MEM_PERM_R);
    format();
}

KObject *hid_shmem(void) {
    plat_mutex_lock(&g.lock);
    ensure();
    plat_mutex_unlock(&g.lock);
    return g.shm;
}

void hid_shmem_batch(int begin) {
    static int on = -1;
    if (on < 0) on = (int)cfg_int("hid-batch");
    if (!on) return;
    plat_mutex_lock(&g.lock);
    ensure();
    kern_shmem_batch(g.shm, begin);
    plat_mutex_unlock(&g.lock);
}

// ---- lifos
static void lifo_push(uint32_t lifo, const void *state, uint32_t n, uint32_t entry) {   // g.lock held
    uint64_t tail, count, seq;
    memcpy(&tail, g.mem + lifo + 0x10, 8), memcpy(&count, g.mem + lifo + 0x18, 8);
    uint64_t next = count ? (tail + 1) % LIFO_CAP : 0;
    uint32_t at = lifo + 0x20 + (uint32_t)next * entry;
    memcpy(&seq, g.mem + at, 8);
    put64(at, seq | 1);              // odd: being written
    put(at + 8, state, n);
    put64(at, (seq | 1) + 1);        // even again
    put64(lifo + 0x10, next);
    if (count < LIFO_CAP) put64(lifo + 0x18, count + 1);
}

typedef struct { uint64_t sampling, buttons; int32_t lx, ly, rx, ry; uint32_t attributes, pad; } CommonState;
_Static_assert(sizeof(CommonState) == 0x28, "NpadCommonState");

void hid_shmem_npad_sample(int npad, uint32_t style, uint64_t sampling, const PadState *ps, uint32_t attributes) {
    if (npad < 0 || npad >= HID_NPADS) return;
    uint32_t base = NPAD_BASE + (uint32_t)npad * NPAD_STRIDE;
    plat_mutex_lock(&g.lock);
    ensure();
    for (int k = 0; k < NSTYLES; k++) {
        CommonState e = {.sampling = sampling};
        if (ps && style == 1u << STYLE_BIT[k]) {   // the style the controller shows reads it; the others read idle
            e.buttons = ps->buttons, e.lx = ps->lx, e.ly = ps->ly, e.rx = ps->rx, e.ry = ps->ry;
            e.attributes = attributes;
        }
        lifo_push(base + STYLE_LIFO[k], &e, sizeof e, COMMON_ENTRY);
    }
    plat_mutex_unlock(&g.lock);
}

// The handles this SDK makes (read in a run, 2026-12-22): device 2 for a whole controller and Handheld (0x00020003,
// 0x00022004), 0 for a left Joy-Con (0x00000006), 1 for a right one (0x00010007). One sensor each: any device value is
// that sensor. Taking 0 only, no motion reached the game but a pair's.
// doc: docs/dev/reference/input.md#six-axis-sensors
int hid_shmem_six_axis_lifo(uint32_t style_index, uint32_t device) {
    if (device > 2) return -1;
    switch (style_index) {
    case 3: return 0;   // FullKey
    case 4: return 1;   // Handheld
    case 5: return device <= 1 ? 2 + (int)device : -1;   // JoyDual: left, right
    case 6: return 4;   // JoyLeft
    case 7: return 5;   // JoyRight
    default: return -1;
    }
}

void hid_shmem_six_axis_sample(int npad, int lifo, const SixAxisState *s) {
    if (npad < 0 || npad >= HID_NPADS || lifo < 0 || lifo > 5) return;
    plat_mutex_lock(&g.lock);
    ensure();
    lifo_push(NPAD_BASE + (uint32_t)npad * NPAD_STRIDE + SIX_AXIS_LIFO[lifo], s, sizeof *s, SIX_AXIS_ENTRY);
    plat_mutex_unlock(&g.lock);
}

// ---- an npad's fixed fields
void hid_shmem_npad_identity(int npad, const NpadIdentity *id) {
    if (npad < 0 || npad >= HID_NPADS) return;
    uint32_t base = NPAD_BASE + (uint32_t)npad * NPAD_STRIDE;
    plat_mutex_lock(&g.lock);
    ensure();
    put(base + 0x8, id->full_color, sizeof id->full_color);
    put(base + 0x14, id->joy_color, sizeof id->joy_color);
    put32(base + 0x4188, id->device_type);
    put64(base + 0x4190, id->system_properties);
    put(base + 0x419c, id->battery, sizeof id->battery);
    put32(base + 0x0, id->style);
    plat_mutex_unlock(&g.lock);
}

// The npad condition as this SDK reads it: nn::hid::detail::GetNpadJoyHoldType (sdk+0x640160) takes the hold type
// at +8 when the byte at +0xc is set, else returns 2202-0710, on which nn::hid::GetNpadJoyHoldType aborts; every
// front of the controller applet calls that first (ShowControllerSupport, sdk+0x6805b0). +0 and +4 (the last active
// npad and its flag) are read only by hid::system's GetLastActiveNpadController, which this game does not import:
// they stay zero.
// doc: docs/dev/reference/input.md#the-shared-memory
#define NPAD_CONDITION 0x3e200u
void hid_shmem_npad_hold_type(uint32_t hold) {
    static const uint8_t valid = 1;
    plat_mutex_lock(&g.lock);
    ensure();
    put32(NPAD_CONDITION + 0x8, hold);
    put(NPAD_CONDITION + 0xc, &valid, 1);   // after the value: a reader that sees the flag sees the value
    plat_mutex_unlock(&g.lock);
}

// Reset both copies. A previous controller test may already have filled any of the sample rings.
// doc: docs/dev/reference/input.md#how-to-test-it
void hid_shmem_test_reset(void) {
    plat_mutex_lock(&g.lock);
    if (g.shm) {
        memset(g.mem, 0, sizeof g.mem);
        kern_shmem_write(g.shm, 0, g.mem, sizeof g.mem);
        format();
    }
    plat_mutex_unlock(&g.lock);
}

void hid_shmem_read(uint32_t off, void *out, uint32_t n) {
    plat_mutex_lock(&g.lock);
    ensure();
    if (off <= HID_SHMEM_SIZE && n <= HID_SHMEM_SIZE - off) memcpy(out, g.mem + off, n);
    plat_mutex_unlock(&g.lock);
}
