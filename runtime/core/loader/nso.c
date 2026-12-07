// NSO loading: header, LZ4-compressed segments with their SHA-256, MOD0, the dynamic section.
// doc: docs/dev/reference/loader.md#modules
//
// Adapted from mkw-recomp runtime/core/boot/loader.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c)
// 2026 Adrià; itself from MacNativeGames' loader.c and LAS Recomp, MIT): the NSO header fields, MOD0, the dynamic tags
// read. The LZ4 block decoder is written from the format's specification (lz4_Block_format.md); the segment hash check
// and the symbol count from DT_GNU_HASH are ours, matching recomp/nso.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/sha256.h"
#include "memory/mem.h"
#include "module.h"
#include "platform/platform.h"

#define PAGE 0x1000ull

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// LZ4 block format: sequences of [token][literal length...][literals][offset][match length...]. Returns the bytes
// written, or -1 on a malformed block.
static int64_t lz4_block(const uint8_t *src, uint64_t n, uint8_t *dst, uint64_t cap) {
    uint64_t i = 0, o = 0;
    while (i < n) {
        uint8_t tok = src[i++];
        uint64_t lit = tok >> 4;
        if (lit == 15) {
            uint8_t b;
            do {
                if (i >= n) return -1;
                b = src[i++];
                lit += b;
            } while (b == 255);
        }
        if (lit > n - i || lit > cap - o) return -1;
        memcpy(dst + o, src + i, lit);
        i += lit;
        o += lit;
        if (i == n) break;   // the last sequence has literals only
        if (n - i < 2) return -1;
        uint64_t off = (uint64_t)src[i] | (uint64_t)src[i + 1] << 8;
        i += 2;
        if (!off || off > o) return -1;
        uint64_t len = (tok & 15) + 4ull;
        if ((tok & 15) == 15) {
            uint8_t b;
            do {
                if (i >= n) return -1;
                b = src[i++];
                len += b;
            } while (b == 255);
        }
        if (len > cap - o) return -1;
        for (uint64_t k = 0; k < len; k++, o++) dst[o] = dst[o - off];   // overlapping copies repeat bytes
    }
    return (int64_t)o;
}

static int segment(const uint8_t *f, uint64_t fsize, const uint8_t *hdr, int k, uint64_t base, const char *name) {
    static const char *seg[3] = {"text", "rodata", "data"};
    uint32_t file_off = rd32(hdr + 0x10 + 0x10 * k), mem_off = rd32(hdr + 0x14 + 0x10 * k);
    uint32_t size = rd32(hdr + 0x18 + 0x10 * k), stored = rd32(hdr + 0x60 + 4 * k);
    uint32_t flags = rd32(hdr + 0xC);
    uint8_t *dst = (uint8_t *)(uintptr_t)(base + mem_off);
    if ((uint64_t)file_off + stored > fsize) {
        rt_say("loader: %s %s segment runs past the file's end", name, seg[k]);
        return 0;
    }
    if (flags >> k & 1) {
        if (lz4_block(f + file_off, stored, dst, size) != (int64_t)size) {
            rt_say("loader: %s %s segment does not decompress to %u bytes (damaged file?)", name, seg[k], size);
            return 0;
        }
    } else {
        if (stored != size) return 0;
        memcpy(dst, f + file_off, size);
    }
    if (flags >> (3 + k) & 1) {
        uint8_t h[32];
        sha256(dst, size, h);
        if (memcmp(h, hdr + 0xA0 + 0x20 * k, 32)) {
            rt_say("loader: %s %s segment fails its SHA-256 (damaged file: extract the ExeFS again)", name, seg[k]);
            return 0;
        }
    }
    return 1;
}

static uint32_t gnu_hash_count(const uint32_t *h) {
    uint32_t nb = h[0], symoff = h[1], bloom = h[2];
    const uint32_t *buckets = h + 4 + bloom * 2, *chain = buckets + nb;
    uint32_t last = 0;
    for (uint32_t i = 0; i < nb; i++)
        if (buckets[i] > last) last = buckets[i];
    if (last < symoff) return symoff;
    while (!(chain[last - symoff] & 1)) last++;
    return last + 1;
}

// doc: docs/dev/reference/loader.md#modules
int ldr_dynamic(Module *m) {
    uint64_t b = m->base;
    uint32_t mod0 = *(const uint32_t *)(uintptr_t)(b + 4);
    const uint8_t *mh = (const uint8_t *)(uintptr_t)(b + mod0);
    if (mod0 + 0x1cull > m->size || memcmp(mh, "MOD0", 4)) {
        rt_say("loader: %s has no MOD0 header", m->name);
        return 0;
    }
    const int64_t *dyn = (const int64_t *)(uintptr_t)(b + mod0 + (int32_t)rd32(mh + 4));
    m->mod0 = b + mod0;
    m->dynamic = (uint64_t)(uintptr_t)dyn;
    const uint32_t *hash = NULL, *gnu = NULL;
    for (; dyn[0]; dyn += 2) {
        uint64_t v = (uint64_t)dyn[1];
        switch (dyn[0]) {
        case 4: hash = (const uint32_t *)(uintptr_t)(b + v); break;
        case 5: m->strtab = (const char *)(uintptr_t)(b + v); break;
        case 6: m->syms = (const ElfSym *)(uintptr_t)(b + v); break;
        case 7: m->rela = b + v; break;
        case 8: m->relasz = v; break;
        case 12: m->init = b + v; break;
        case 13: m->fini = b + v; break;
        case 23: m->jmprel = b + v; break;
        case 2: m->pltrelsz = v; break;
        case 25: m->init_array = b + v; break;
        case 27: m->init_array_size = v; break;
        case 35: m->relrsz = v; break;
        case 36: m->relr = b + v; break;
        case 0x6ffffef5: gnu = (const uint32_t *)(uintptr_t)(b + v); break;
        default: break;
        }
    }
    if (!m->syms || !m->strtab) {
        rt_say("loader: %s has no symbol table", m->name);
        return 0;
    }
    m->nsyms = hash ? hash[1] : gnu ? gnu_hash_count(gnu) : 0;
    return 1;
}

int ldr_load_nso(const char *path, const char *name, uint64_t base, uint64_t slot_size, Module *out) {
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", name);
    uint64_t fsize;
    uint8_t *f = plat_file_read(path, &fsize);
    if (!f) {
        rt_say("loader: cannot read %s (run tools/prepare/extract.py first)", path);
        return 0;
    }
    int ok = 0;
    if (fsize < 0x100 || memcmp(f, "NSO0", 4)) {
        rt_say("loader: %s is not an NSO", path);
        goto done;
    }
    uint64_t data_off = rd32(f + 0x34), data_size = rd32(f + 0x38), bss = rd32(f + 0x3C);
    uint64_t size = (data_off + data_size + bss + PAGE - 1) & ~(PAGE - 1);
    if (size > slot_size) {
        rt_say("loader: %s needs %#llx bytes, its layout slot has %#llx (another game version?)", name,
               (unsigned long long)size, (unsigned long long)slot_size);
        goto done;
    }
    if (!mem_module_commit(base, size)) {
        rt_say("loader: cannot commit %s at %#llx", name, (unsigned long long)base);
        goto done;
    }
    *out = (Module){.base = base, .size = size, .text_size = rd32(f + 0x18), .ro_off = rd32(f + 0x24),
                    .ro_size = rd32(f + 0x28), .data_off = data_off, .data_size = data_size, .bss_size = bss};
    snprintf(out->name, sizeof out->name, "%s", name);
    memcpy(out->build_id, f + 0x40, 32);
    for (int k = 0; k < 3; k++)
        if (!segment(f, fsize, f, k, base, name)) goto done;
    ok = ldr_dynamic(out);
    if (ok)
        rt_log("loader: %s at %#llx size %#llx (text %#llx, rodata %#llx+%#llx, data %#llx+%#llx, bss %#llx), %u "
               "symbols, init %#llx", name, (unsigned long long)base, (unsigned long long)size,
               (unsigned long long)out->text_size, (unsigned long long)out->ro_off, (unsigned long long)out->ro_size,
               (unsigned long long)data_off, (unsigned long long)data_size, (unsigned long long)bss, out->nsyms,
               (unsigned long long)out->init);
done:
    free(f);
    return ok;
}

void ldr_seal(const Module *m) { mem_module_seal(m->name, m->base, m->text_size, m->data_off, m->size, 0); }
