// NVNprogram and the shaders it is made of. doc: docs/dev/reference/nvn-objects.md#programs
//
// What the console does: the game hands the driver, per stage, the GPU address of compiled code (in a pool) and a
// CPU pointer to its control section; the driver reads the control section and keeps what binding needs.
// What we do: every stage is checked (control magic 0x98761234, stage at +0x56, code size at +0x44, code inside a
// pool); its bytes are copied once per distinct shader and named by its key, sha256(control section + code trimmed
// as mkw-recomp's tools/shaders cut it), the name a later translation uses. The shader's own constants (bank 1, the
// control section's +0x3c size and +0x40 offset in the code area) sit past the cut, where the padding is: they are
// kept beside the code, outside the key. The back end gets each shader once, then programs by serial. With shader-dump
// on, each new shader is written to <shader-dir>/<key>.ctl, .code and, when it has constants, .c1.
// The layout of NVNshaderData ({code GPU address, control pointer}, 16 bytes) and of the control section (0xd8 bytes)
// is NVN1's, which mkw-recomp checked on another NVN2 game; each program is checked against it here, and a program
// that does not fit stops the run.
// Ported from mkw-recomp 6de36c19 runtime/gfx/nvn/procs/nvn2.c (program key and trim), MIT; THIRD_PARTY_NOTICES.md.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/mem_account.h"
#include "base/sha256.h"
#include "gfx_backend.h"
#include "nvn_obj.h"

#define CONTROL_BYTES 0xd8u
#define CONTROL_MAGIC 0x98761234u
#define SPH_BYTES 0x80u
#define NOP_LOW16 0x7918u
#define MAX_CODE (16u << 20)

// ---- trimming the code: the game's code size counts padding up to the next program
static int sph_stage(const uint8_t *code) {   // the stage a graphics shader header says, -1 when none
    uint32_t w;
    memcpy(&w, code, 4);
    if (((w & 0x1f) != 1 && (w & 0x1f) != 2) || ((w >> 5) & 0x1f) != 4) return -1;
    uint32_t t = (w >> 10) & 0xf;
    return t >= 1 && t <= 5 ? (int)t - 1 : -1;
}

static uint32_t code_length(const uint8_t *code, uint32_t size) {
    static const uint8_t zero[16];
    uint32_t first = size >= SPH_BYTES && sph_stage(code) >= 0 ? SPH_BYTES : 0;
    for (uint32_t at = first; at + 16 <= size; at += 16) {
        if (!memcmp(code + at, zero, 16)) return at;
        uint16_t prev;
        if (at > first) {
            memcpy(&prev, code + at - 16, 2);
            if (prev == NOP_LOW16 && at + 4 <= size && sph_stage(code + at) >= 0) return at;
        }
    }
    return size;
}

// ---- the shader table: one entry per distinct shader, found again by where the game keeps it
typedef struct Shader {
    GfxShader s;
    const uint8_t *src_control;   // where the game's bytes were when first seen
    uint64_t src_code, fp;
} Shader;

static Shader **g_shaders;   // by id - 1
static uint64_t g_nshaders, g_cap;
static PlatMutex g_lock;
static uint64_t g_lookups, g_new, g_with_c1, g_c1_outside;

static uint64_t fingerprint(const uint8_t *control, const uint8_t *code, uint32_t size) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < CONTROL_BYTES; i++) h = (h ^ control[i]) * 0x100000001b3ull;
    for (uint32_t i = 0; i < size && i < 256; i++) h = (h ^ code[i]) * 0x100000001b3ull;
    return h;
}

static void dump(const GfxShader *s) {
    static int on = -1;
    if (on < 0) on = cfg_bool("shader-dump");
    if (!on) return;
    char hex[65], path[1200];
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", s->key[i]);
    const char *dir = cfg_str("shader-dir");
    plat_mkdir_p(dir);
    snprintf(path, sizeof path, "%s/%s.c1", dir, hex);   // also beside a dump made before constants were kept
    if (s->c1_size && !plat_file_exists(path)) plat_file_write(path, s->c1, s->c1_size);
    snprintf(path, sizeof path, "%s/%s.code", dir, hex);
    if (plat_file_exists(path)) return;
    snprintf(path, sizeof path, "%s/%s.ctl", dir, hex);
    plat_file_write(path, s->control, s->control_size);
    snprintf(path, sizeof path, "%s/%s.code", dir, hex);
    plat_file_write(path, s->code, s->code_size);
}

// The shader's own constants (bank 1): +0x3c their size, +0x40 where they start in the code area, which the game's
// size (+0x44) covers, padding and constants included. Their size (0: none); *at their offset. Constants that do not
// fit in the area are logged and not kept (none of this game's).
static uint32_t own_constants(const uint8_t *control, uint32_t size, uint32_t *at) {
    uint32_t n, off;
    memcpy(&n, control + 0x3c, 4), memcpy(&off, control + 0x40, 4);
    if (n && (uint64_t)off + n > size) {
        __atomic_add_fetch(&g_c1_outside, 1, __ATOMIC_RELAXED);
        rt_log("nvn: a stage-%u shader declares %u bytes of its own constants at +%#x, past its code area of %u bytes: "
               "not kept, its bank 1 reads zeros", control[0x56], n, off, size);
        return 0;
    }
    *at = off;
    return n;
}

static Shader *shader_new(const uint8_t *control, const uint8_t *code, uint32_t size, int stage) {
    uint32_t len = code_length(code, size), c1_at = 0, c1 = own_constants(control, size, &c1_at);
    Shader *e = calloc(1, sizeof *e);
    uint8_t *bytes = malloc(CONTROL_BYTES + len + c1 + 1);
    if (!e || !bytes) rt_fatal("nvn: out of host memory for shaders");
    ma_add(ma_row(MA_HOST, "NVN front end: shader code kept by key", MA_OTHER), (int64_t)(CONTROL_BYTES + len + c1));
    memcpy(bytes, control, CONTROL_BYTES);
    memcpy(bytes + CONTROL_BYTES, code, len);
    memcpy(bytes + CONTROL_BYTES + len, code + c1_at, c1);
    sha256(bytes, CONTROL_BYTES + len, e->s.key);   // the key leaves the constants out (sm86/front/container.py)
    e->s.stage = stage, e->s.control = bytes, e->s.control_size = CONTROL_BYTES;
    e->s.code = bytes + CONTROL_BYTES, e->s.code_size = len;
    if (c1) e->s.c1 = bytes + CONTROL_BYTES + len, e->s.c1_size = c1;
    return e;
}

// One shader: the same key and the same constants (two shaders of one key with other constants keep their own ids).
static int same_shader(const GfxShader *a, const GfxShader *b) {
    if (memcmp(a->key, b->key, 32) || a->c1_size != b->c1_size) return 0;
    return !a->c1_size || !memcmp(a->c1, b->c1, a->c1_size);
}

// The shader id for one stage of a program (fatal when the stage does not fit the layout this runtime knows).
static uint64_t shader_of(uint64_t data, const uint8_t *control, const char *proc, int *stage_out) {
    uint32_t magic, size;
    uint16_t stage;
    if (!control) nvn_fail(proc, "a stage without a control section");
    memcpy(&magic, control, 4), memcpy(&size, control + 0x44, 4), memcpy(&stage, control + 0x56, 2);
    if (magic != CONTROL_MAGIC) nvn_fail(proc, "control section %p has magic %#x, not %#x", (const void *)control, magic, CONTROL_MAGIC);
    if (stage > 7) nvn_fail(proc, "control section %p names stage %u", (const void *)control, stage);
    uint64_t avail;
    const uint8_t *code = nvn_gpu_to_host(data, &avail);
    if (!code || size > avail || size > MAX_CODE) nvn_fail(proc, "code at GPU %#llx (%u bytes) is not inside a pool", (unsigned long long)data, size);
    *stage_out = stage;
    uint64_t fp = fingerprint(control, code, size);
    plat_mutex_lock(&g_lock);
    g_lookups++;
    for (uint64_t i = g_nshaders; i-- > 0;) {   // newest first: a program is usually set right after its shaders load
        Shader *e = g_shaders[i];
        if (e->src_control == control && e->src_code == data && e->fp == fp) {
            plat_mutex_unlock(&g_lock);
            return e->s.id;
        }
    }
    plat_mutex_unlock(&g_lock);
    Shader *e = shader_new(control, code, size, stage);
    e->src_control = control, e->src_code = data, e->fp = fp;
    plat_mutex_lock(&g_lock);
    for (uint64_t i = 0; i < g_nshaders; i++)   // the same shader loaded at another place: one id
        if (same_shader(&g_shaders[i]->s, &e->s)) {
            uint64_t id = g_shaders[i]->s.id;
            g_shaders[i]->src_control = control, g_shaders[i]->src_code = data, g_shaders[i]->fp = fp;
            plat_mutex_unlock(&g_lock);
            free((void *)e->s.control), free(e);
            return id;
        }
    if (g_nshaders == g_cap && !(g_shaders = realloc(g_shaders, (g_cap = g_cap ? g_cap * 2 : 1024) * sizeof *g_shaders)))
        rt_fatal("nvn: out of host memory for shaders");
    e->s.id = g_nshaders + 1;
    g_shaders[g_nshaders++] = e;
    g_new++;
    g_with_c1 += e->s.c1_size != 0;
    plat_mutex_unlock(&g_lock);
    gfx_backend()->shader(&e->s);
    dump(&e->s);
    return e->s.id;
}

const GfxShader *nvn_shader(uint64_t id) { return id && id <= g_nshaders ? &g_shaders[id - 1]->s : NULL; }
uint64_t nvn_shader_count(void) { return g_nshaders; }

// ---- programs
typedef struct { uint64_t data; const uint8_t *control; } ShaderData;   // NVNshaderData

static GfxProgram program_info(const NvnProgram *p) {
    GfxProgram g = {p->h.serial, p->stage_mask, {0}};
    memcpy(g.shader, p->shader, sizeof g.shader);
    return g;
}

static void set_shaders(NvnProgram *p, int n, const ShaderData *sd, const char *proc) {
    if (n < 0 || n > 8 || (n && !sd)) nvn_fail(proc, "%d stages at %p", n, (const void *)sd);
    if (p->stage_mask) {
        GfxProgram old = program_info(p);
        gfx_backend()->program(&old, 0);
    }
    memset(p->shader, 0, sizeof p->shader);
    p->stage_mask = 0, p->nstages = n;
    for (int i = 0; i < n; i++) {
        int stage;
        uint64_t id = shader_of(sd[i].data, sd[i].control, proc, &stage);
        if (p->stage_mask >> stage & 1) nvn_fail(proc, "stage %d given twice", stage);
        p->shader[stage] = id, p->stage_mask |= 1u << stage;
    }
    p->h.serial = nvn_serial_next();   // a new program for the back ends: its bindings changed
    if (p->stage_mask & (1u << 3 | 1u << 4)) {   // the stadium's tessellated grass, the sea of clouds: which, when
        static int logged;
        const GfxShader *tc = p->shader[3] ? gfx_shader(p->shader[3]) : NULL, *te = p->shader[4] ? gfx_shader(p->shader[4]) : NULL;
        if (logged++ < 16)
            rt_log("nvn: program %llu has tessellation stages: tcs %02x%02x%02x%02x tes %02x%02x%02x%02x",
                   (unsigned long long)p->h.serial, tc ? tc->key[0] : 0, tc ? tc->key[1] : 0, tc ? tc->key[2] : 0,
                   tc ? tc->key[3] : 0, te ? te->key[0] : 0, te ? te->key[1] : 0, te ? te->key[2] : 0, te ? te->key[3] : 0);
    }
    GfxProgram g = program_info(p);
    gfx_backend()->program(&g, 1);
}

// NVNboolean nvnProgramInitialize(NVNprogram *program, NVNdevice *device)
NVN_HOST(nvnProgramInitialize) {
    void *g = arg_p(c, 0);
    if (nvn_obj_find(&nvn_fam_program, g)) nvn_obj_free(&nvn_fam_program, g, "nvnProgramInitialize");
    nvn_obj_new(&nvn_fam_program, g);
    ret_x(c, 1);
}

NVN_HOST(nvnProgramFinalize) {
    NvnProgram *p = nvn_program_of(arg_p(c, 0), "nvnProgramFinalize");
    if (p->stage_mask) {
        GfxProgram g = program_info(p);
        gfx_backend()->program(&g, 0);
    }
    nvn_obj_free(&nvn_fam_program, arg_p(c, 0), "nvnProgramFinalize");
}

NVN_HOST(nvnProgramSetDebugLabel) { nvn_label(&nvn_program_of(arg_p(c, 0), "nvnProgramSetDebugLabel")->h, arg_p(c, 1)); }
NVN_HOST(nvnProgramSetSampleShading) { nvn_program_of(arg_p(c, 0), "nvnProgramSetSampleShading")->sample_shading = nvn_arg_i32(c, 1); }

// NVNboolean nvnProgramSetShaders(NVNprogram *program, int count, const NVNshaderData *stages)
NVN_HOST(nvnProgramSetShaders) {
    set_shaders(nvn_program_of(arg_p(c, 0), "nvnProgramSetShaders"), nvn_arg_i32(c, 1), arg_p(c, 2), "nvnProgramSetShaders");
    ret_x(c, 1);
}

// NVNboolean nvnProgramSetShadersExt(NVNprogram *program, int count, const NVNshaderDataExt *stages): entries of
// 0x18 bytes {code, control, reserved}; a non-zero reserved field is a layout this runtime does not know.
NVN_HOST(nvnProgramSetShadersExt) {
    NvnProgram *p = nvn_program_of(arg_p(c, 0), "nvnProgramSetShadersExt");
    int n = nvn_arg_i32(c, 1);
    const uint64_t *e = arg_p(c, 2);
    ShaderData sd[8];
    if (n < 0 || n > 8 || (n && !e)) nvn_fail("nvnProgramSetShadersExt", "%d stages at %p", n, (const void *)e);
    for (int i = 0; i < n; i++) {
        if (e[3 * i + 2]) nvn_fail("nvnProgramSetShadersExt", "stage %d: reserved field %#llx", i, (unsigned long long)e[3 * i + 2]);
        sd[i] = (ShaderData){e[3 * i], (const uint8_t *)(uintptr_t)e[3 * i + 1]};
    }
    set_shaders(p, n, sd, "nvnProgramSetShadersExt");
    ret_x(c, 1);
}

// NVNboolean nvnProgramInitializeFromBuilder(NVNprogram *program, const NVNprogramBuilder *builder). The builder (the
// driver's layout): +0x18 sample shading, +0x28 stage count, +0x30 stages.
NVN_HOST(nvnProgramInitializeFromBuilder) {
    void *g = arg_p(c, 0);
    const uint8_t *b = arg_p(c, 1);
    int32_t n, shading;
    uint64_t stages;
    memcpy(&shading, b + 0x18, 4), memcpy(&n, b + 0x28, 4), memcpy(&stages, b + 0x30, 8);
    if (nvn_obj_find(&nvn_fam_program, g)) nvn_obj_free(&nvn_fam_program, g, "nvnProgramInitializeFromBuilder");
    NvnProgram *p = nvn_obj_new(&nvn_fam_program, g);
    p->sample_shading = shading;
    set_shaders(p, n, (const ShaderData *)(uintptr_t)stages, "nvnProgramInitializeFromBuilder");
    ret_x(c, 1);
}

void nvn_shader_report(void) {
    rt_log("nvn: shaders: %llu distinct, %llu program stages looked up; %llu with their own constants (bank 1), %llu "
           "whose constants lie outside their code area (not kept)", (unsigned long long)g_new,
           (unsigned long long)g_lookups, (unsigned long long)g_with_c1, (unsigned long long)g_c1_outside);
}
