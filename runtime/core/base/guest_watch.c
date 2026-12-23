// Guest bytes watched in the step log or dumped every step: the census tool of packets C to G (which fields of the
// match count steps: frame-pipeline.md#step-counters), kept for the next developer.
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
//
//   MTF_DIAG_WATCH=item,...         guest bytes written to the step log, the items separated there by '|' (at most 4096
//                                   bytes in all). An item is hexaddr[>hexoff...]:len: each '>' reads the 64-bit pointer
//                                   at the address so far and adds the offset (a pointer chain); an address not mapped
//                                   writes '-' for the item
//   MTF_DIAG_DUMP=path;lo-hi;items  the same kind of items in binary, one record a step from step lo to hi (u64 step,
//                                   then per item a byte 1 or 0 for mapped and its len bytes): a census of the guest's
//                                   counters (which change once a step whatever a step is worth)
//
// Both are read on the game's main thread (draw_skip_point's), so the state has one owner and no lock.
#include "guest_watch.h"

#include <stdlib.h>

#include "base/log.h"
#include "memory/mem.h"

enum { ITEMS = 32, HOPS = 4, WATCH_MAX = 4096 };
typedef struct {
    uint64_t addr, off[HOPS];
    int hops, len;
} WatchItem;

static WatchItem g_watch[ITEMS], g_dump[ITEMS];
static int g_nwatch, g_ndump;
static FILE *g_dump_out;
static uint64_t g_dump_lo, g_dump_hi;

// hexaddr[>hexoff...]:len items separated by ','; a malformed item ends the list (the log says so). Returns the count.
static int load_items(const char *v, WatchItem *out, int max_bytes, const char *what) {
    int total = 0, n = 0;
    while (*v && n < ITEMS) {
        WatchItem w = {0};
        char *end;
        w.addr = strtoull(v, &end, 16);
        while (*end == '>' && w.hops < HOPS) w.off[w.hops++] = strtoull(end + 1, &end, 16);
        if (!w.addr || *end != ':' || (w.len = (int)strtol(end + 1, &end, 0)) <= 0 || total + w.len > max_bytes ||
            (*end && *end != ',')) {
            rt_say("draw-skip: %s item %d is not hexaddr[>hexoff...]:len (or past %d bytes); the items before it are "
                   "used", what, n + 1, max_bytes);
            break;
        }
        total += w.len, out[n++] = w;
        v = *end ? end + 1 : end;
    }
    return n;
}

// The item's bytes now, or NULL when a pointer of its chain or the bytes are not mapped.
static const uint8_t *item_bytes(const WatchItem *w) {
    uint64_t a = w->addr;
    for (int h = 0; h < w->hops; h++) {
        if (!mem_guest_ok(a, 8, 0)) return NULL;
        a = *(const uint64_t *)(uintptr_t)a + w->off[h];
    }
    return a && mem_guest_ok(a, (uint64_t)w->len, 0) ? (const uint8_t *)(uintptr_t)a : NULL;
}

static void load_dump(const char *v) {
    char path[512];
    unsigned long long lo, hi;
    int at = 0;
    if (sscanf(v, "%511[^;];%llu-%llu;%n", path, &lo, &hi, &at) != 3 || !at) {
        rt_say("draw-skip: MTF_DIAG_DUMP is not path;lo-hi;items");
        return;
    }
    if (!(g_ndump = load_items(v + at, g_dump, 1 << 20, "MTF_DIAG_DUMP"))) return;
    if (!(g_dump_out = fopen(path, "wb"))) {
        rt_say("draw-skip: cannot write the dump %s; the run goes on without it", path);
        return;
    }
    setvbuf(g_dump_out, NULL, _IOFBF, 1 << 20);
    g_dump_lo = lo, g_dump_hi = hi;
}

int guest_watch_init(void) {
    const char *v;
    if ((v = getenv("MTF_DIAG_WATCH")) && *v) g_nwatch = load_items(v, g_watch, WATCH_MAX, "MTF_DIAG_WATCH");
    if ((v = getenv("MTF_DIAG_DUMP")) && *v) load_dump(v);
    return g_dump_out != NULL;
}

int guest_watch_items(void) { return g_nwatch; }

void guest_watch_write(FILE *f) {
    for (int i = 0; i < g_nwatch; i++) {
        const uint8_t *b = item_bytes(&g_watch[i]);
        if (i) fputc('|', f);
        if (!b) fputc('-', f);
        else
            for (int j = 0; j < g_watch[i].len; j++) fprintf(f, "%02x", b[j]);
    }
}

void guest_watch_dump(uint64_t s) {
    static const uint8_t zeros[4096];
    if (!g_dump_out || s < g_dump_lo || s > g_dump_hi) return;
    fwrite(&s, 8, 1, g_dump_out);
    for (int i = 0; i < g_ndump; i++) {
        const uint8_t *b = item_bytes(&g_dump[i]);
        fputc(b != NULL, g_dump_out);
        if (b) fwrite(b, 1, (size_t)g_dump[i].len, g_dump_out);
        else
            for (int left = g_dump[i].len; left > 0; left -= (int)sizeof zeros)
                fwrite(zeros, 1, left < (int)sizeof zeros ? (size_t)left : sizeof zeros, g_dump_out);
    }
}

void guest_watch_finish(void) {
    if (g_dump_out) fclose(g_dump_out), g_dump_out = NULL;
}
