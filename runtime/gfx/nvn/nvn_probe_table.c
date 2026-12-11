// The NVN driver probe's reading of sdk's image: the procedure names, the pointer table and which procedures are pure
// accessors. doc: docs/dev/reference/nvn-objects.md#the-drivers-procedure-table
//
// The rules of tools/survey/nvn_driver.py (proc_table, pointer_table, code_refs, is_trampoline, is_pure), the same
// steps in the same order, so the probe and the survey find the same table; the survey stays as the developer's
// cross-check (nvn-objects.md#the-probe). Written for mtf-recomp-v2.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn_probe_int.h"

#define RET 0xD65F03C0u
#define RETAA 0xD65F0BFFu
#define RETAB 0xD65F0FFFu

static uint32_t word(const NvnImage *im, uint64_t off) {
    uint32_t w = 0;
    if (off + 4 <= im->size) memcpy(&w, im->img + off, 4);
    return w;
}

static int is_rel(const NvnImage *im, uint64_t off) {
    return off + 8 <= im->size && (im->rel[off >> 3] >> (off & 7) & 1);
}

static uint64_t addend(const NvnImage *im, uint64_t off) {
    uint64_t v;
    memcpy(&v, im->img + off, 8);
    return v - im->base;
}

static int ident_char(uint8_t c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

// [p, q) is a non-empty run of identifier characters (Python's IDENT.fullmatch)
static int ident(const NvnImage *im, uint64_t p, uint64_t q) {
    if (p >= q) return 0;
    for (uint64_t i = p; i < q; i++)
        if (!ident_char(im->img[i])) return 0;
    return 1;
}

static int64_t find(const NvnImage *im, const char *needle, uint64_t n) {
    for (uint64_t i = 0; i + n <= im->size; i++)
        if (im->img[i] == (uint8_t)needle[0] && !memcmp(im->img + i, needle, n)) return (int64_t)i;
    return -1;
}

static int64_t sign(uint64_t v, int bits) { return v & (1ull << (bits - 1)) ? (int64_t)v - (1ll << bits) : (int64_t)v; }

static int64_t adrp_page(uint32_t w, uint64_t pc) {
    uint64_t imm = ((w >> 29) & 3) | (uint64_t)((w >> 5) & 0x7FFFF) << 2;
    return (int64_t)(pc & ~0xFFFull) + sign(imm, 21) * 4096;
}

static int is_trampoline(const NvnImage *im, uint64_t a) {
    return (word(im, a) & 0x9F000000u) == 0x90000000u && (word(im, a + 12) & 0xFFFFFC1Fu) == 0xD61F0000u;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

// code_refs: the starts an adrp + add pair of .text computes (a register's page forgotten when an add of another
// register's page writes it, as the survey does)
static void code_refs(const NvnImage *im, const uint64_t *starts, size_t ns, uint8_t *refd) {
    int64_t page[32];
    uint8_t has[32] = {0};
    for (uint64_t pc = 0; pc + 4 <= im->text_size; pc += 4) {
        uint32_t w = word(im, pc);
        if ((w & 0x9F000000u) == 0x90000000u) {   // ADRP
            page[w & 31] = adrp_page(w, pc), has[w & 31] = 1;
        } else if ((w & 0xFFC00000u) == 0x91000000u) {   // ADD (immediate, 64-bit, no shift)
            unsigned rn = (w >> 5) & 31, rd = w & 31;
            if (!has[rn]) continue;
            int64_t a = page[rn] + ((w >> 10) & 0xFFF);
            if (a >= 0) {
                uint64_t key = (uint64_t)a;
                const uint64_t *hit = bsearch(&key, starts, ns, sizeof *starts, cmp_u64);
                if (hit) refd[hit - starts] = 1;
            }
            if (rd != rn) has[rd] = 0;
        }
    }
}

// pointer_table: the run of n relocated pointers the driver's lookup reads: referenced by code and pointing at
// functions, not at the trampolines a second table of the same length holds
static int pointer_table(const NvnImage *im, NvnProbeTable *t, char *why, size_t cap) {
    size_t ns = 0, room = 1024;
    uint64_t *starts = malloc(room * sizeof *starts);
    for (uint64_t o = 0; starts && o + 8 <= im->size; o++) {
        if (!is_rel(im, o) || addend(im, o) >= im->text_size) continue;
        int k = 1;
        while (k < t->n && is_rel(im, o + 8ull * k)) k++;
        if (k < t->n) continue;
        if (ns == room) {
            uint64_t *more = realloc(starts, 2 * room * sizeof *starts);
            if (!more) break;
            starts = more, room *= 2;
        }
        starts[ns++] = o;   // in increasing order: sorted, as the survey sorts them
    }
    uint8_t *refd = starts ? calloc(ns ? ns : 1, 1) : NULL;
    if (!refd) {
        free(starts);
        snprintf(why, cap, "out of memory reading the pointer tables");
        return 0;
    }
    code_refs(im, starts, ns, refd);
    int ok = 0;
    for (size_t i = 0; i < ns && !ok; i++) {
        if (!refd[i]) continue;
        int tramp = 0;
        for (int k = 0; k < 16 && k < t->n && !tramp; k++) tramp = is_trampoline(im, addend(im, starts[i] + 8ull * k));
        if (tramp) continue;
        for (int k = 0; k < t->n; k++) t->offs[k] = addend(im, starts[i] + 8ull * k);
        ok = 1;
    }
    free(refd);
    free(starts);
    if (!ok) snprintf(why, cap, "sdk: no pointer table of the NVN procedures is referenced by code");
    return ok;
}

// doc: docs/dev/reference/nvn-objects.md#pure-accessors
int nvn_probe_pure(const NvnImage *im, uint64_t entry) {
    enum { LO = 0x100, HI = 0x2000, MAX_SEEN = 512, MAX_TODO = 1024 };
    uint8_t seen[(LO + HI) / 4] = {0};
    uint64_t todo[MAX_TODO];
    int ntodo = 0, nseen = 0;
    todo[ntodo++] = entry;
    while (ntodo) {
        uint64_t pc = todo[--ntodo];
        for (;;) {
            int in = pc + LO >= entry && pc < entry + HI && !(pc & 3);
            if (in && seen[(pc + LO - entry) / 4]) break;   // a path already followed
            if (nseen > MAX_SEEN || !in) return 0;
            seen[(pc + LO - entry) / 4] = 1, nseen++;
            uint32_t w = word(im, pc);
            if ((w & 0xFC000000u) == 0x14000000u) {   // B
                pc = (uint64_t)((int64_t)pc + sign(w & 0x3FFFFFF, 26) * 4);
                continue;
            }
            int ret = w == RET || w == RETAA || w == RETAB;
            if ((w & 0xFC000000u) == 0x94000000u || ((w & 0xFE000000u) == 0xD6000000u && !ret))
                return 0;   // BL, BR, BLR and their PAC forms (not a return)
            if (ret) break;
            uint32_t exc = w & 0xFFE0001Fu;
            if (exc == 0xD4000001u || exc == 0xD4200000u || (w & 0xFFD00000u) == 0xD5100000u)
                return 0;   // SVC, BRK, MRS/MSR
            if ((w & 0x9F000000u) == 0x90000000u && adrp_page(w, pc) >= (int64_t)(im->data_off & ~0xFFFull))
                return 0;   // ADRP into the writable segments
            int64_t to = -1;
            if ((w & 0xFF000010u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u)   // B.cond, CBZ / CBNZ
                to = (int64_t)pc + sign((w >> 5) & 0x7FFFF, 19) * 4;
            else if ((w & 0x7E000000u) == 0x36000000u)   // TBZ / TBNZ
                to = (int64_t)pc + sign((w >> 5) & 0x3FFF, 14) * 4;
            if (to != -1) {   // a target before the module fails the window's test when the survey reaches it
                if (to < 0 || ntodo == MAX_TODO) return 0;
                todo[ntodo++] = (uint64_t)to;
            }
            pc += 4;
        }
    }
    return 1;
}

// doc: docs/dev/reference/nvn-objects.md#the-drivers-procedure-table
int nvn_probe_table(const NvnImage *im, NvnProbeTable *t, char *why, size_t cap) {
    static const char key[] = "\0QueueFinish\0";
    int64_t at = find(im, key, sizeof key - 1);
    if (at < 0) {
        snprintf(why, cap, "sdk: no NVN procedure names (\"QueueFinish\") in this module");
        return 0;
    }
    uint64_t s = (uint64_t)at + 1, e = s;
    for (;;) {   // the pool's start: the first name of the run (the one before it is not NUL-terminated data)
        uint64_t p = s - 1;
        while (p > 0 && im->img[p - 1]) p--;   // just past the NUL before s - 1 (0 when there is none)
        if (!ident(im, p, s - 1)) break;
        s = p;
    }
    for (;;) {
        uint64_t q = e;
        while (q < im->size && im->img[q]) q++;
        if (q >= im->size) {
            snprintf(why, cap, "sdk: the NVN name pool runs to the end of the module");
            return 0;
        }
        if (!ident(im, e, q)) break;
        e = q + 1;
    }
    uint64_t table = (e + 3) & ~3ull;
    int64_t pool = (int64_t)s - (int64_t)word(im, table + 4);   // name 1 starts the identifiers found
    const char *prev = NULL;
    t->n = 0;
    for (;;) {
        int64_t a = pool + (int64_t)word(im, table + 4ull * (uint64_t)t->n);
        if (a < 0 || a >= (int64_t)e) break;
        const char *name = (const char *)im->img + a;
        if (prev && strcmp(name, prev) <= 0) break;
        if (t->n == NVN_PROBE_MAX_PROCS) {
            snprintf(why, cap, "sdk: the NVN name table holds more than %d names (NVN_PROBE_MAX_PROCS)", t->n);
            return 0;
        }
        t->names[t->n++] = name;
        prev = name;
    }
    if (t->n < 100) {
        snprintf(why, cap, "sdk: the NVN name table at %#llx holds only %d sorted names", (unsigned long long)table,
                 t->n);
        return 0;
    }
    if (!pointer_table(im, t, why, cap)) return 0;
    for (int i = 0; i < t->n; i++) t->pure[i] = (uint8_t)nvn_probe_pure(im, t->offs[i]);
    return 1;
}
