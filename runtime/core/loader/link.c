// Relocations and import binding across the loaded modules (rtld's job on the console).
// doc: docs/dev/reference/loader.md#relocations-and-import-binding
//
// Adapted from mkw-recomp runtime/core/boot/loader.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c)
// 2026 Adrià): the relocation types, RELR, the resolve order (override by name, then the first module in load order
// that defines the name, weak names to 0). Changed: a strong name nothing defines is counted and logged by name, and
// the boot binds each such name to a trap of its own that names it when called (core/boot/boot.c; mkw-recomp shared
// one trap): rtld on the console binds lazily, so such an import fails only if it is called (main's Abort() never
// is); our own hash table per module.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "module.h"

#define R_AARCH64_ABS64 257
#define R_AARCH64_GLOB_DAT 1025
#define R_AARCH64_JUMP_SLOT 1026
#define R_AARCH64_RELATIVE 1027

static uint32_t fnv(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static int defined(const ElfSym *s) { return s->st_shndx != 0 && (s->st_info >> 4) != 0; }   // global or weak

static void build_hash(Module *m) {
    uint32_t n = 1;
    while (n < m->nsyms * 2 + 1) n <<= 1;
    m->hash = calloc(n, sizeof *m->hash);   // symbol index + 1; 0 empty
    m->hash_size = n;
    if (!m->hash) {
        rt_say("loader: no memory for %s's symbol table", m->name);
        exit(70);
    }
    for (uint32_t i = 1; i < m->nsyms; i++) {
        if (!defined(&m->syms[i])) continue;
        const char *name = m->strtab + m->syms[i].st_name;
        for (uint32_t h = fnv(name) & (n - 1);; h = (h + 1) & (n - 1))
            if (!m->hash[h]) {
                m->hash[h] = i + 1;
                break;
            } else if (!strcmp(m->strtab + m->syms[m->hash[h] - 1].st_name, name)) {
                break;   // a name twice in one module: the first wins
            }
    }
}

uint64_t ldr_symbol(const Module *m, const char *name) {
    if (!m->hash) return 0;
    for (uint32_t h = fnv(name) & (m->hash_size - 1); m->hash[h]; h = (h + 1) & (m->hash_size - 1)) {
        const ElfSym *s = &m->syms[m->hash[h] - 1];
        if (!strcmp(m->strtab + s->st_name, name)) return m->base + s->st_value;
    }
    return 0;
}

const char *ldr_symbol_at(const Module *m, uint64_t addr, uint64_t *start) {
    const ElfSym *best = NULL;   // the nearest function at or below addr
    uint64_t at = 0;
    for (uint32_t i = 1; i < m->nsyms; i++) {
        const ElfSym *s = &m->syms[i];
        if (!s->st_shndx || (s->st_info & 0xf) != 2) continue;   // defined functions
        uint64_t a = m->base + s->st_value;
        if (a <= addr && (!best || a > at || (a == at && s->st_size > best->st_size))) best = s, at = a;
    }
    // past its end: code with no exported name (the SVC stubs, local functions)
    if (!best || (best->st_size && addr >= at + best->st_size)) return NULL;
    if (start) *start = at;
    return m->strtab + best->st_name;
}

typedef struct { Module *mods; int n; LdrOverride override; int unresolved; } Linker;

static int resolve(Linker *L, Module *m, uint32_t si, uint64_t *out) {
    const ElfSym *s = &m->syms[si];
    const char *name = m->strtab + s->st_name;
    if ((s->st_info >> 4) == 0) {   // local: the module's own address
        *out = s->st_shndx ? m->base + s->st_value : 0;
        return 1;
    }
    uint64_t a = L->override ? L->override(name) : 0;
    for (int i = 0; !a && i < L->n; i++) a = ldr_symbol(&L->mods[i], name);
    if (a) {
        *out = a;
        return 1;
    }
    if ((s->st_info >> 4) == 2) {   // an undefined weak name is 0
        *out = 0;
        return 1;
    }
    return 0;
}

static void reloc_one(Linker *L, Module *m, uint64_t off, uint32_t type, uint32_t si, int64_t add) {
    uint64_t *at = (uint64_t *)(uintptr_t)(m->base + off);
    if (off + 8 > m->size || off < m->data_off) {
        rt_say("loader: %s relocation at +%#llx outside its data segment", m->name, (unsigned long long)off);
        L->unresolved++;
        return;
    }
    if (type == R_AARCH64_RELATIVE) {
        *at = m->base + (uint64_t)add;
        return;
    }
    if (type != R_AARCH64_ABS64 && type != R_AARCH64_GLOB_DAT && type != R_AARCH64_JUMP_SLOT) {
        rt_say("loader: %s relocation type %u at +%#llx is not handled", m->name, type, (unsigned long long)off);
        L->unresolved++;
        return;
    }
    uint64_t s;
    if (!resolve(L, m, si, &s)) {
        rt_say("loader: %s imports %s, which no module defines and no host function replaces", m->name,
               m->strtab + m->syms[si].st_name);
        L->unresolved++;
        *at = 0;
        return;
    }
    *at = s + (uint64_t)add;
}

static void rela_table(Linker *L, Module *m, uint64_t tab, uint64_t size) {
    const uint64_t *r = (const uint64_t *)(uintptr_t)tab;
    for (uint64_t i = 0; i < size / 24; i++)
        reloc_one(L, m, r[3 * i], (uint32_t)r[3 * i + 1], (uint32_t)(r[3 * i + 1] >> 32), (int64_t)r[3 * i + 2]);
}

static void relr_table(Module *m) {
    const uint64_t *r = (const uint64_t *)(uintptr_t)m->relr;
    uint64_t where = 0;
    for (uint64_t i = 0; i < m->relrsz / 8; i++) {
        if (!(r[i] & 1)) {
            where = r[i];
            *(uint64_t *)(uintptr_t)(m->base + where) += m->base;
            where += 8;
        } else {
            for (int b = 1; b < 64; b++)
                if (r[i] >> b & 1) *(uint64_t *)(uintptr_t)(m->base + where + 8ull * (b - 1)) += m->base;
            where += 63 * 8;
        }
    }
}

int ldr_link(Module *mods, int n, LdrOverride override) {
    Linker L = {mods, n, override, 0};
    for (int i = 0; i < n; i++) build_hash(&mods[i]);
    for (int i = 0; i < n; i++) {
        Module *m = &mods[i];
        int before = L.unresolved;
        if (m->relr) relr_table(m);
        if (m->rela) rela_table(&L, m, m->rela, m->relasz);
        if (m->jmprel) rela_table(&L, m, m->jmprel, m->pltrelsz);
        rt_log("loader: %s linked: %llu RELA, %llu PLT, %llu RELR words, %d unresolved", m->name,
               (unsigned long long)(m->relasz / 24), (unsigned long long)(m->pltrelsz / 24),
               (unsigned long long)(m->relrsz / 8), L.unresolved - before);
    }
    return L.unresolved;
}
