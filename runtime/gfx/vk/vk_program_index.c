// The player's BNSH programs and their FSHA input types and pass roles, written by tools/shaders/programs.py.
// Verify a bounded file before publishing it. A missing or old index leaves the existing full pipelines usable.
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/sha256.h"
#include "vk_int.h"

typedef struct {
    uint8_t magic[8];
    uint32_t version, count;
    uint8_t digest[32];
    VkProgramRec record[];
} ProgramFile;
_Static_assert(sizeof(ProgramFile) == 48 && sizeof(VkProgramRec) == 164, "tools/shaders/programs.py");
enum { MAX_PROGRAMS = 131072 };
static ProgramFile *index_file;

static int valid(const ProgramFile *f, size_t size) {
    if (size < sizeof *f || memcmp(f->magic, "MTFPROG", 8) || f->version != 1 || f->count > MAX_PROGRAMS ||
        size != sizeof *f + f->count * sizeof *f->record) return 0;
    uint8_t hash[32];
    sha256(f->record, size - sizeof *f, hash);
    if (memcmp(hash, f->digest, sizeof hash)) return 0;
    static const uint8_t zero[32];
    for (uint32_t i = 0; i < f->count; i++) {
        const VkProgramRec *p = &f->record[i];
        if (!memcmp(p->key[0], zero, 32) || p->roles & ~31u ||
            (!memcmp(p->key[3], zero, 32) != !memcmp(p->key[4], zero, 32)) ||
            (i && memcmp(p[-1].key, p->key, sizeof p->key) >= 0)) return 0;
    }
    return 1;
}

void vk_program_index_close(void) {
    free(index_file);
    index_file = NULL;
}

size_t vk_program_index_open(const char *dirs) {
    vk_program_index_close();
    char list[4096];
    snprintf(list, sizeof list, "%s", dirs ? dirs : "");
    for (char *d = list, *end; d; d = end) {
        end = strchr(d, ';');
        if (end) *end++ = 0;
        if (!*d) continue;
        char path[4200];
        snprintf(path, sizeof path, "%s/programs.bin", d);
        PlatFile *file = plat_file_open(path);
        if (!file) continue;
        int64_t n = plat_file_size(file);
        size_t limit = sizeof(ProgramFile) + MAX_PROGRAMS * sizeof(VkProgramRec);
        ProgramFile *f = n > 0 && (uint64_t)n <= limit ? malloc((size_t)n) : NULL;
        int ok = f && plat_file_pread(file, f, (uint64_t)n, 0) == n && valid(f, (size_t)n);
        plat_file_close(file);
        if (!ok) {
            free(f);
            rt_log("vk programs: cannot verify %s, run Setup again to restore the index", path);
            continue;
        }
        index_file = f;
        rt_log("vk programs: %u graphics programs from %s", f->count, path);
        return f->count;
    }
    return 0;
}

size_t vk_program_count(void) { return index_file ? index_file->count : 0; }

const VkProgramRec *vk_program_record(size_t i) {
    return index_file && i < index_file->count ? &index_file->record[i] : NULL;
}

// Role metadata is only a hint. The draw still checks the live render targets, depth and input image.
unsigned vk_program_roles(VkShader *const st[6]) {
    if (!index_file || !st[0] || !st[1]) return 0;
    uint8_t key[5][32] = {0};
    for (int i = 0; i < 5; i++)
        if (st[i]) vk_keys_shader_bytes(key[i], st[i]->key);
    size_t lo = 0, hi = index_file->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const VkProgramRec *r = &index_file->record[mid];
        int cmp = memcmp(key, r->key, sizeof key);
        if (!cmp) return r->roles;
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }
    return 0;
}
