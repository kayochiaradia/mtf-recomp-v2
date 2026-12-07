// hid's shared memory: formatted as the console's hid does, then sampled every 4 ms into the npads' lifos.
// doc: docs/dev/reference/input.md#the-shared-memory
//
// The format is this SDK's own nn::hid::server::InitializeSharedMemoryFormat (sdk+0x659a80), read instruction by
// instruction: every lifo's capacity set to 17 (the input detector's 16 entries to 2), everything else zero. The npad
// layout is what the SDK's readers read: npad i at 0x9a00 + i * 0x5000 (NpadSharedMemoryAccessor::Attach,
// sdk+0x63fd14), its style set at +0, the colours at +8 and +0x14, the style lifos from +0x28 (0x350 bytes each:
// a 0x20-byte header {?, capacity, tail, count} and 17 entries of {u64 sequence, NpadCommonState}), device type at
// +0x4188, system properties +0x4190, battery levels from +0x419c. A reader (GetNpadStates, sdk+0x640540) takes the
// entry at `tail` and the ones before it, retries while an entry's sequence is odd or changes under it, and wants the
// states' sampling numbers consecutive; so a write makes the sequence odd, writes the state, makes it even, then moves
// tail and count.
#include "hid_shmem.h"

#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "memory/mem.h"
#include "platform/platform.h"

#define NPAD_BASE 0x9a00u
#define NPAD_STRIDE 0x5000u
#define NPADS 10
#define LIFO_CAP 17
#define COMMON_ENTRY 0x30u              // u64 sequence + NpadCommonState (0x28)
#define PERIOD_NS 4000000ull            // see input.md#sampling (not measured on a Switch 2)

// The style lifos of an npad, in the order the format lays them out: FullKey, Handheld, JoyDual, JoyLeft, JoyRight,
// Palma, SystemExt (NpadStyleTag bits 0, 1, 2, 3, 4, 5, 29).
static const uint32_t STYLE_LIFO[] = {0x28, 0x378, 0x6c8, 0xa18, 0xd68, 0x10b8, 0x1408};
static const uint32_t STYLE_BIT[] = {0, 1, 2, 3, 4, 5, 29};
#define NSTYLES 7

enum { ATTR_CONNECTED = 1u << 0 };
// NpadSystemProperties of a Pro Controller: ABXY oriented, + and - and the d-pad present (bits 11, 13, 14, 15).
#define PRO_SYSTEM_PROPERTIES ((1ull << 11) | (1ull << 13) | (1ull << 14) | (1ull << 15))
#define BATTERY_FULL 4u

static struct {
    PlatMutex lock;            // everything below; taken before the kernel's (kern_shmem_write)
    KObject *shm;
    uint8_t mem[HID_SHMEM_SIZE];   // what the shared memory holds
    uint32_t styles;           // SetSupportedNpadStyleSet
    uint32_t ids[NPADS];
    int nids, active;
    PadDevice *pad;            // player 1
    int disconnected;          // DisconnectNpad took it off: a console's controller stays off until pressed again
    uint32_t style[NPADS];     // the style each npad shows
    KObject *style_event[NPADS];
    uint64_t sample[NPADS];    // each npad's next sampling number
    uint64_t start_ns, samples;
    PlatThread *thread;
    volatile int stop;
} g = {.lock = PLAT_MUTEX_INIT};

int hid_npad_index(uint32_t id) {   // GetInternalState's mapping (sdk+0x63f6bc)
    return id < 8 ? (int)id : id == 0x20 ? 8 : id == 0x10 ? 9 : -1;
}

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
    for (int n = 0; n < NPADS; n++)
        for (size_t i = 0; i < sizeof NPAD_LIFOS / sizeof *NPAD_LIFOS; i++)
            put64(NPAD_BASE + n * NPAD_STRIDE + NPAD_LIFOS[i] + 8, LIFO_CAP);
    for (uint32_t e = 0; e < 16; e++) put64(0x5200 + e * 0x80 + 8, 2);   // the input detector
}

KObject *hid_shmem(void) {
    plat_mutex_lock(&g.lock);
    if (!g.shm) {
        g.shm = kern_shmem_new(HID_SHMEM_SIZE, MEM_PERM_R);
        format();
    }
    plat_mutex_unlock(&g.lock);
    return g.shm;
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

static void sample_npad(int i, const PadState *ps) {   // g.lock held
    uint32_t base = NPAD_BASE + (uint32_t)i * NPAD_STRIDE;
    CommonState s = {.sampling = g.sample[i]++};
    for (int k = 0; k < NSTYLES; k++) {
        CommonState e = s;
        if (g.style[i] == 1u << STYLE_BIT[k] && ps) {   // the style the controller shows reads it; the others read idle
            e.buttons = ps->buttons, e.lx = ps->lx, e.ly = ps->ly, e.rx = ps->rx, e.ry = ps->ry;
            e.attributes = ATTR_CONNECTED;
        }
        lifo_push(base + STYLE_LIFO[k], &e, sizeof e, COMMON_ENTRY);
    }
}

static void sampler(void *arg) {
    (void)arg;
    uint64_t next = plat_now_ns();
    while (!g.stop) {
        PadState ps;
        plat_mutex_lock(&g.lock);
        if (g.pad && g.style[0]) {
            g.pad->sample(g.pad, plat_now_ns() - g.start_ns, &ps);
            sample_npad(0, &ps);
            g.samples++;
        }
        plat_mutex_unlock(&g.lock);
        next += PERIOD_NS;
        uint64_t now = plat_now_ns();
        if (next > now) plat_sleep_ns(next - now);
        else next = now;   // late (a stalled host): no burst of catch-up samples
    }
}

// ---- which npad has a controller
static int id_supported(uint32_t id) {
    for (int k = 0; k < g.nids; k++)
        if (g.ids[k] == id) return 1;
    return 0;
}

static void write_identity(int i) {   // g.lock held: the npad's fixed fields for its style
    uint32_t base = NPAD_BASE + (uint32_t)i * NPAD_STRIDE, on = g.style[i] != 0;
    uint32_t full[3] = {on ? 0u : 2u, on ? g.pad->main_color : 0, on ? g.pad->sub_color : 0};   // 0 Ok, 2 NoController
    uint32_t joy[5] = {2, 0, 0, 0, 0};
    put(base + 0x8, full, sizeof full);
    put(base + 0x14, joy, sizeof joy);
    put32(base + 0x4188, on ? g.pad->device_type : 0);
    put64(base + 0x4190, on ? PRO_SYSTEM_PROPERTIES : 0);
    put32(base + 0x419c, on ? BATTERY_FULL : 0);
    put32(base + 0x0, g.style[i]);
}

static void reconnect(void) {   // g.lock held
    uint32_t want = g.active && g.pad && !g.disconnected && (g.styles & g.pad->style) && id_supported(0) ? g.pad->style : 0;
    if (want == g.style[0]) return;
    g.style[0] = want;
    write_identity(0);
    if (g.style_event[0]) kern_event_signal(g.style_event[0]);
    rt_log("hid: %s %s npad No1", g.pad ? g.pad->name : "controller", want ? "connected to" : "disconnected from");
    if (want && !g.thread) {
        g.thread = plat_thread_start(sampler, NULL, 0, "hid sampler");
        if (!g.thread) rt_fatal("hid: cannot start the sampling thread");
    }
}

void hid_npad_set_styles(uint32_t styles) {
    plat_mutex_lock(&g.lock);
    g.styles = styles;
    reconnect();
    plat_mutex_unlock(&g.lock);
}

void hid_npad_set_ids(const uint32_t *ids, int n) {
    plat_mutex_lock(&g.lock);
    g.nids = n < NPADS ? n : NPADS;
    memcpy(g.ids, ids, (size_t)g.nids * 4);
    reconnect();
    plat_mutex_unlock(&g.lock);
}

void hid_npad_activate(void) {
    plat_mutex_lock(&g.lock);
    g.active = 1;
    reconnect();
    plat_mutex_unlock(&g.lock);
}

uint32_t hid_npad_styles(void) { return g.styles; }

uint32_t hid_npad_style(uint32_t id) {
    int i = hid_npad_index(id);
    return i < 0 ? 0 : __atomic_load_n(&g.style[i], __ATOMIC_ACQUIRE);
}

void hid_npad_disconnect(uint32_t id) {
    if (hid_npad_index(id) != 0) return;   // only No1 has a controller here
    plat_mutex_lock(&g.lock);
    g.disconnected = 1;
    reconnect();
    plat_mutex_unlock(&g.lock);
}

void hid_npad_attach(PadDevice *d) {
    plat_mutex_lock(&g.lock);
    g.pad = d;
    g.start_ns = plat_now_ns();
    plat_mutex_unlock(&g.lock);
}

KObject *hid_npad_style_event(uint32_t id) {
    int i = hid_npad_index(id);
    if (i < 0) return NULL;
    plat_mutex_lock(&g.lock);
    if (!g.style_event[i]) g.style_event[i] = kern_event_new(0);
    KObject *r = kern_event_readable(g.style_event[i]);
    plat_mutex_unlock(&g.lock);
    return r;
}

void hid_report(void) {
    g.stop = 1;
    rt_log("hid: %llu samples of npad No1 (%s), supported styles %#x", (unsigned long long)g.samples,
           g.style[0] ? "connected" : "not connected", g.styles);
}
