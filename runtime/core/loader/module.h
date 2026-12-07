// A loaded module (an NSO of the ExeFS): its image in guest memory, dynamic section, symbols and relocations; the
// linker that applies the relocations and binds imports across modules. doc: docs/dev/reference/loader.md
#pragma once
#include <stdint.h>

typedef struct {
    uint32_t st_name;
    uint8_t st_info, st_other;
    uint16_t st_shndx;
    uint64_t st_value, st_size;
} ElfSym;

typedef struct Module {
    char name[16];
    uint64_t base, size;                  // image with .bss, page-aligned, at its layout base
    uint64_t text_size, ro_off, ro_size, data_off, data_size, bss_size;
    uint8_t build_id[32];
    uint64_t mod0, dynamic;               // absolute: the MOD0 header and the dynamic section
    uint64_t init, fini;                  // absolute DT_INIT / DT_FINI (0 when absent)
    uint64_t init_array, init_array_size;
    const ElfSym *syms;
    const char *strtab;
    uint32_t nsyms;
    uint64_t rela, relasz, jmprel, pltrelsz, relr, relrsz;
    uint32_t *hash;                       // our own open-addressing table of defined global/weak symbols
    uint32_t hash_size;
} Module;

// Reads an NSO file into guest memory at base (the layout's slot of slot_size bytes): segments decompressed and
// hash-checked, .bss zeroed, MOD0 and the dynamic section parsed. 1 on success; the log says why not.
int ldr_load_nso(const char *path, const char *name, uint64_t base, uint64_t slot_size, Module *out);

// Host functions that replace an SDK name for every module (registry of ARCHITECTURE.md section 4): the linker binds
// a name the table holds to the host function instead of any module's definition.
typedef uint64_t (*LdrOverride)(const char *name);

// Reads MOD0 and the dynamic section of an image already in guest memory at m->base (m->name and m->size set):
// mod0, dynamic, symbols, relocation tables, init / fini. 1 on success; the log says why not.
int ldr_dynamic(Module *m);

// Maps an NRO the game handed to nn::ro into its layout slot as ldr:ro does on the console (the NRO and its .bss
// buffer move there: memory/mem.h mem_map_code; text RX, rodata R, data and .bss RW, states AliasCode /
// AliasCodeData) and reads it into out. The caller has validated the NRO (ldr:ro's checks). 1 on success.
// doc: docs/dev/reference/nro-module.md#mapping
int ldr_map_nro(const char *name, uint64_t slot, uint64_t slot_size, uint64_t nro, uint64_t nro_size, uint64_t bss,
                uint64_t bss_size, Module *out);

// Applies every module's relocations and binds its imports: a name resolves to the override, else to the first
// module in load order that defines it, else (weak) to 0. Returns the number of strong names nothing defines; each
// is logged by name.
int ldr_link(Module *mods, int n, LdrOverride override);

// A defined global or weak symbol of m, absolute; 0 when m does not define name.
uint64_t ldr_symbol(const Module *m, const char *name);

// Write-protects text and rodata, records the segments for QueryMemory (memory/mem.h).
void ldr_seal(const Module *m);

// The name of the symbol of m whose function contains addr (exported or internal), for reports; NULL if none.
const char *ldr_symbol_at(const Module *m, uint64_t addr, uint64_t *start);
