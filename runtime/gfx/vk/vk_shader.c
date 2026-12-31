// Translated shaders by key, and the programs that group them. doc: docs/dev/reference/vk-shaders.md
//
// The front end names every shader by its key (sha256 of control and code). The translation (sm86/, run ahead by
// tools/shaders/translate_all.py) leaves <key>.spv and <key>.json (sm86-interface.md) in a shader folder, and a pack of
// them (shaders.pack, vk_shader_pack.c); the back end loads a translation from the pack, or from the two files when the
// folder has no pack in use or the pack lacks the key, ahead of its use (vk_shader_preload.c: all of them at the start,
// on background threads) or at its first use; it checks the description's needs against the capability table, renumbers the module's
// bindings into its stage's range of the pipeline's one descriptor set (VK_STAGE_BINDINGS per stage) and makes the
// module. A key found in no folder is translated on a dev machine (vk-translate): the shader's bytes are written to the
// dump folder and the same tool runs on that one key, on a worker thread (the draws that need it are skipped and
// logged until it is ready) or at once (replays: the picture of a frame does not depend on timing). A translation is
// loaded once per key and stage and shared by every front-end shader with that key; it may be loaded by key before
// any of them exists (vk_shader_by_key: pipelines made ahead), and the first one made then adopts it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/json.h"
#include "base/mem_account.h"
#include "vk_int.h"

#if defined(_WIN32)
#define strtok_r strtok_s   // the same contract in the Windows C library
#endif

// Two tables. A translation (TrEntry) is one per key and stage: its module, its interface, its module variants. It is
// loaded on the first use of a front-end shader with that key, or ahead of it by key (vk_shader_by_key: pipelines made
// before the game made the shader). A front-end shader (ShEntry) keeps what is its own (its id, its constants in bank
// 1, its control section) and takes the translation's fields once that is loaded: two front-end shaders with one key
// and different constants share one translation (an already loaded one is adopted, not loaded again).
// doc: docs/dev/reference/vk-shaders.md#translations-and-front-end-shaders
typedef struct TrEntry {
    VkShader s;                // s.tid: the translation's number; s.id 0; s.tr NULL
    int state;                 // 0 not looked up (or not found ahead of its use), 1 loaded or refused, 3 being loaded
    int translating;           // a front-end shader with this key is being translated at run time (vk-translate)
    PlatMutex var_lock;        // its module variants (pipelines are made on more than one thread)
    struct TrEntry *next;
} TrEntry;
typedef struct ShEntry {
    VkShader s;                // s.tr: its translation
    int state;                 // 0 not looked up, 1 loaded or refused, 2 translating
    struct ShEntry *next;
} ShEntry;
typedef struct Prog { uint64_t serial; uint32_t mask; uint64_t shader[8]; int alive; struct Prog *next; } Prog;

enum { BUCKETS = 4096 };
static ShEntry *g_sh[BUCKETS];
static TrEntry *g_tr[BUCKETS];
static Prog *g_prog[BUCKETS];
static PlatMutex g_lock;         // the three tables; the translation queue
static PlatCond g_cond;
static PlatCond g_loaded_cond;   // a translation being loaded by another thread is done (with g_lock)
static uint64_t g_ntr;           // translations made: the last tid
static uint64_t g_loaded, g_translated, g_missing, g_translate_ns, g_ahead, g_adopted;
static uint64_t g_bank1, g_bank1_none;   // loaded shaders that read bank 1; those of them with no constants
// Translation loads by who asked (LOAD_USE, LOAD_PREWARM, LOAD_PRELOAD): how many, their time and the longest. A load at
// first use is on the thread that draws (vk-shaders.md#loaded-at-the-start). Under g_lock.
enum { LOAD_USE, LOAD_PREWARM, LOAD_PRELOAD, LOAD_KINDS };
static uint64_t g_loads[LOAD_KINDS], g_load_ns[LOAD_KINDS], g_load_max_ns[LOAD_KINDS], g_preload_refused;
static PlatThread *g_worker;
static ShEntry *g_queue[256];
static int g_qhead, g_qtail, g_stop;

static const char *STAGE[] = {"vertex", "fragment", "geometry", "tess_control", "tess_evaluation", "compute"};
static const char *STAGE_JSON[] = {"vertex", "fragment", "geometry", "tess_control", "tess_eval", "compute"};
static const VkShaderStageFlagBits VKSTAGE[] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT,
                                                VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
                                                VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_COMPUTE_BIT};

VkShaderStageFlagBits vk_shader_vk_stage(int nvn_stage) { return VKSTAGE[nvn_stage >= 0 && nvn_stage < 6 ? nvn_stage : 0]; }

static uint32_t bucket(uint64_t id) { return (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 52) & (BUCKETS - 1); }
static uint32_t key_bucket(const char *key, int stage) {
    uint64_t h = 0xcbf29ce484222325ull ^ (uint64_t)stage;
    for (int i = 0; i < 64 && key[i]; i++) h = (h ^ (uint8_t)key[i]) * 0x100000001b3ull;
    return bucket(h);
}

// The translation of key and stage, made (not loaded) when new. Caller holds g_lock.
static TrEntry *translation(const char *key, int stage) {
    TrEntry **b = &g_tr[key_bucket(key, stage)];
    for (TrEntry *t = *b; t; t = t->next)
        if (t->s.stage == stage && !strcmp(t->s.key, key)) return t;
    TrEntry *t = calloc(1, sizeof *t);
    if (!t) rt_fatal("vk: out of host memory for a shader");
    t->s.tid = ++g_ntr, t->s.stage = stage;
    memcpy(t->s.key, key, 64);
    t->next = *b, *b = t;
    return t;
}

void vk_shader_note(const GfxShader *g) {
    ShEntry *e = calloc(1, sizeof *e);
    if (!e) rt_fatal("vk: out of host memory for a shader");
    e->s.id = g->id, e->s.stage = g->stage, e->s.control = g->control, e->s.code = g->code;
    e->s.code_size = g->code_size, e->s.control_size = g->control_size;
    e->s.c1 = g->c1, e->s.c1_size = g->c1_size;   // kept by the front end (nvn-objects.md#programs)
    for (int i = 0; i < 32; i++) snprintf(e->s.key + 2 * i, 3, "%02x", g->key[i]);
    plat_mutex_lock(&g_lock);
    e->s.tr = &translation(e->s.key, e->s.stage)->s;
    e->s.tid = e->s.tr->tid;
    e->next = g_sh[bucket(g->id)], g_sh[bucket(g->id)] = e;
    plat_mutex_unlock(&g_lock);
}

void vk_program_note(const GfxProgram *p, int alive) {
    plat_mutex_lock(&g_lock);
    Prog *r = g_prog[bucket(p->serial)];
    while (r && r->serial != p->serial) r = r->next;
    if (!r) {
        r = calloc(1, sizeof *r);
        r->serial = p->serial, r->next = g_prog[bucket(p->serial)], g_prog[bucket(p->serial)] = r;
    }
    r->mask = p->stage_mask, r->alive = alive;
    memcpy(r->shader, p->shader, sizeof r->shader);
    plat_mutex_unlock(&g_lock);
}

int vk_program_get(uint64_t serial, uint32_t *mask, uint64_t shader[8]) {
    plat_mutex_lock(&g_lock);
    Prog *r = g_prog[bucket(serial)];
    while (r && r->serial != serial) r = r->next;
    if (r) *mask = r->mask, memcpy(shader, r->shader, sizeof r->shader);
    plat_mutex_unlock(&g_lock);
    return r != NULL;
}

// ---- the interface description
static const struct { const char *name; uint8_t kind; } KINDS[] = {
    {"uniform_bank", VKB_UNIFORM_BANK}, {"bank_words", VKB_BANK_WORDS}, {"storage", VKB_STORAGE},
    {"texture", VKB_TEXTURE}, {"image", VKB_IMAGE}, {"viewport_fix", VKB_VIEWPORT_FIX}};

static int parse_binding(const Json *b, VkBinding *o, char *why, size_t cap) {
    const char *kind = json_str(b, "kind");
    for (size_t i = 0; kind && i < sizeof KINDS / sizeof *KINDS; i++)
        if (!strcmp(kind, KINDS[i].name)) o->kind = KINDS[i].kind;
    if (!o->kind) return snprintf(why, cap, "binding kind %s unknown here", kind ? kind : "(none)"), 0;
    o->binding = (uint16_t)json_int(b, "binding", 0);
    if (o->kind == VKB_VIEWPORT_FIX) return 1;   // no field of its own
    if (o->kind == VKB_UNIFORM_BANK || o->kind == VKB_BANK_WORDS) {
        o->bank = (uint8_t)json_int(b, "bank", 0);
        const Json *fx = json_get(b, "fixed_bytes");
        for (const Json *c = fx ? fx->child : NULL; c; c = c->next)
            if ((uint32_t)c->num + 16 > o->bank_need) o->bank_need = ((uint32_t)c->num & ~15u) + 16;
        return 1;
    }
    const Json *h = json_get(b, o->kind == VKB_STORAGE ? "address" : "handle");
    o->bank = (uint8_t)json_int(h, "bank", 0), o->byte = (uint32_t)json_int(h, "byte", 0);
    o->written = (uint8_t)json_bool(b, "written"), o->atomic = (uint8_t)json_bool(b, "atomic");
    if (o->kind == VKB_IMAGE && !json_get(b, "written")) o->written = 1;   // a translation before "written": assume it
    if (json_bool(b, "bindless")) return snprintf(why, cap, "a bindless handle (bank %u) is not implemented", o->bank), 0;
    const char *type = json_str(b, "type");
    if (type) {
        snprintf(o->type, sizeof o->type, "%s", type);
        o->shadow = strstr(type, "Shadow") != NULL, o->ms = strstr(type, "MS") != NULL;
        o->integer = type[0] == 'i', o->uinteger = type[0] == 'u';
    }
    return 1;
}

// A need the capability table does not name runs on the driver's word. The translator's names are all in the table
// (tests/test_sm86_needs.py), so this is a new capability: said once per name, with the first shader that had it.
static void unknown_need(const VkShader *s, const char *need) {
    static char seen[16][64];
    static int n;
    plat_mutex_lock(&g_lock);   // translations are parsed on several threads, none holding it here
    for (int i = 0; i < n; i++)
        if (!strncmp(seen[i], need, 63)) return (void)plat_mutex_unlock(&g_lock);
    if (n < 16) snprintf(seen[n++], 64, "%s", need);
    plat_mutex_unlock(&g_lock);
    rt_log("vk shader %.12s: need %s is not in the capability table: left to the driver (said once per need)", s->key, need);
}

static int check_needs(VkShader *s, const VkIface *f, char *why, size_t cap) {
    for (const char *n = f->needs; *n; n += strlen(n) + 1) {
        int ok;
        if (!strcmp(n, "warp32")) {
            VkWarpMode mode = vk_caps_warp_mode(&g_vk.caps, VKSTAGE[s->stage], s->workgroup);
            s->pin_warp32 = mode == WARP_PIN_32;
            ok = mode != WARP_UNAVAILABLE;
        } else ok = vk_caps_need(&g_vk.caps, n, VKSTAGE[s->stage]);
        if (ok == 0) return snprintf(why, cap, "the GPU lacks %s for this %s shader", n, STAGE[s->stage]), 0;
        if (ok < 0) unknown_need(s, n);
    }
    if (s->stage == 5 && !vk_caps_compute_fits(&g_vk.caps, s->workgroup, s->shared_bytes, why, cap)) return 0;
    return 1;
}

static uint32_t hexnum(const Json *v) {
    if (!v) return 0;
    if (v->kind == JSON_NUMBER) return (uint32_t)v->num;
    return v->kind == JSON_STRING ? (uint32_t)strtoul(v->str, NULL, 0) : 0;
}

// The description's JSON read into its interface. 0 with why for a text that is not JSON; what the back end refuses
// in it (a format, a stage, a binding it does not implement) is for iface_apply, so that the pack's record, which
// holds the same fields, is refused in the same words. tools/shaders/pack.py iface_record mirrors this reading.
// doc: docs/dev/reference/vk-shaders.md#the-pack
int vk_iface_from_json(VkIface *f, const char *text, size_t n, char *why, size_t cap) {
    Json *j = json_parse(text, n, why, cap);
    if (!j) return 0;
    memset(f, 0, sizeof *f);
    f->format = (uint32_t)json_int(j, "format", 0);
    const char *stage = json_str(j, "stage");
    f->stage = -1;
    for (int i = 0; stage && i < 6; i++)
        if (!strcmp(stage, STAGE_JSON[i])) f->stage = i;
    const Json *b = json_get(j, "bindings");
    for (const Json *c = b ? b->child : NULL; c; c = c->next) f->nbind++;
    int k = 0;
    for (const Json *c = b ? b->child : NULL; c && f->nbind <= VK_STAGE_BINDINGS; c = c->next)
        if (!parse_binding(c, &f->bind[k++], f->refuse, sizeof f->refuse)) break;
    const Json *st = json_get(j, "state");
    f->outputs_mask = hexnum(json_get(st, "targets_mask"));
    f->writes_depth = json_bool(st, "writes_depth"), f->kills = json_bool(st, "kills");
    const Json *wg = json_get(st, "workgroup");
    for (const Json *c = wg ? wg->child : NULL; c && wg; c = c->next) f->workgroup[c == wg->child ? 0 : c == wg->child->next ? 1 : 2] = (uint32_t)c->num;
    f->shared_bytes = (uint32_t)json_int(st, "shared_bytes", 0);
    const char *topo = json_str(st, "input_topology");
    f->gs_input = !topo ? -1 : !strcmp(topo, "points") ? 0 : !strncmp(topo, "lines", 5) ? 1 : 4;
    f->layer_is_viewport = json_bool(st, "layer_is_viewport");
    const Json *io = json_get(j, "io");
    const Json *in = json_get(io, "inputs");
    for (const Json *c = in ? in->child : NULL; c; c = c->next) {
        long g = json_int(c, "generic", -1);
        if (g >= 0 && g < 32) f->inputs_mask |= 1u << g;
    }
    const Json *out = json_get(io, "outputs");
    for (const Json *c = out ? out->child : NULL; c; c = c->next) {
        long g = json_int(c, "generic", -1);
        if (g >= 0 && g < 32) f->outputs_generic |= 1u << g;
    }
    f->passthrough = json_bool(st, "passthrough");
    const Json *needs = json_get(j, "needs");
    size_t at = 0;
    for (const Json *c = needs ? needs->child : NULL; c; c = c->next) {
        size_t len = c->kind == JSON_STRING ? strlen(c->str) + 1 : 0;
        if (at + len >= sizeof f->needs) {
            snprintf(f->refuse, sizeof f->refuse, "a needs list longer than %d bytes", VK_IFACE_NEEDS - 1);
            break;
        }
        if (len) memcpy(f->needs + at, c->str, len), at += len;
    }
    json_free(j);
    return 1;
}

// Checks interface f against this back end and the device, and gives s its fields. 1 when s can be used, else 0 with
// why. The same for a description read from JSON and one from the pack.
static int iface_apply(VkShader *s, const VkIface *f, char *why, size_t cap) {
    if (f->format != 1) return snprintf(why, cap, "interface format %u (this back end reads 1)", f->format), 0;
    if (f->stage != s->stage)
        return snprintf(why, cap, "stage %s, the front end says %s", f->stage < 0 ? "(unknown)" : STAGE_JSON[f->stage], STAGE[s->stage]), 0;
    if (f->nbind > VK_STAGE_BINDINGS) return snprintf(why, cap, "%d bindings (at most %d a stage)", f->nbind, VK_STAGE_BINDINGS), 0;
    if (f->refuse[0]) return snprintf(why, cap, "%s", f->refuse), 0;
    s->bind = calloc(f->nbind ? (size_t)f->nbind : 1, sizeof *s->bind);
    if (!s->bind) return snprintf(why, cap, "out of host memory"), 0;
    memcpy(s->bind, f->bind, (size_t)f->nbind * sizeof *s->bind);
    s->nbind = f->nbind;
    s->outputs_mask = f->outputs_mask, s->writes_depth = f->writes_depth, s->kills = f->kills;
    memcpy(s->workgroup, f->workgroup, sizeof s->workgroup);
    s->shared_bytes = f->shared_bytes, s->gs_input = f->gs_input, s->layer_is_viewport = f->layer_is_viewport;
    s->inputs_mask = f->inputs_mask, s->outputs_generic = f->outputs_generic;
    s->passthrough = s->stage == 2 && f->passthrough;
    return check_needs(s, f, why, cap);
}

// ---- the module: bindings moved into the stage's range (OpDecorate Binding, opcode 71, decoration 33)
static int make_module(VkShader *s, uint32_t *w, size_t nwords, char *why, size_t cap) {
    if (nwords < 5 || w[0] != 0x07230203) return snprintf(why, cap, "not a SPIR-V module"), 0;
    uint32_t base = s->stage == 5 ? 0 : (uint32_t)s->stage * VK_STAGE_BINDINGS;
    for (size_t k = 5; k < nwords;) {
        uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
        if (!len || k + len > nwords) return snprintf(why, cap, "SPIR-V instruction %zu is cut", k), 0;
        if (op == 71 && len >= 4 && w[k + 2] == 33) w[k + 3] += base;
        k += len;
    }
    for (int i = 0; i < s->nbind; i++) s->bind[i].binding += (uint16_t)base;
    s->game_composite = vk_fxaa_interface(s);
    // doc: docs/dev/reference/vk-backend.md#optional-scene-quality
    s->scene_post = s->stage == 1 && !strcmp(s->key, "15814f5d73f665492acd12dfa6dfa5f888b34bf01ac94f8c78c7b463d3987a17");
    // doc: docs/dev/reference/vk-backend.md#the-copy-inside-the-view
    s->scene_copy = s->stage == 1 && !strcmp(s->key, "ca4fcf1b148acc848970fe53f2c488d972610575bb5d2d178ce5e8a71f7304d6");
    if (s->stage != 3 && s->stage != 5) {   // kept for the pipeline variants (vk_spirv.c, vk_spirv_position.c)
        s->spv = malloc(nwords * 4);
        if (s->spv) memcpy(s->spv, w, nwords * 4), s->nspv = nwords;
        if (s->spv) ma_add(ma_row(MA_HOST, "Vulkan back end: SPIR-V kept for pipeline variants", MA_OTHER), (int64_t)nwords * 4);
    }
    uint32_t *own = NULL;
    size_t nown = 0;
    if (s->passthrough && s->spv) {   // its own module copies no generic: each pipeline's copies those written
        char w2[160] = "";
        VkSpirvChange none = {~0u, ~0u, 0, 0};
        own = vk_spirv_change(s->spv, s->nspv, &none, &nown, w2, sizeof w2);
        if (!own) rt_log("vk shader %.16s: the passthrough program's generics cannot be removed (%s): all 32 are "
                         "copied", s->key, w2);
    }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (own ? nown : nwords) * 4,
                                   own ? own : w};
    VkResult r = vkCreateShaderModule(g_vk.dev, &ci, NULL, &s->module);
    free(own);
    if (r != VK_SUCCESS) return snprintf(why, cap, "vkCreateShaderModule: %s", vk_result_name(r)), 0;
    vk_name(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)s->module, "%s %.16s", STAGE[s->stage], s->key);
    return 1;
}

// The NVN2 compute table in bank 0 and the inline constants of bank 1 (control section fields; sm86-shaders.md).
static void control_fields(VkShader *s) {
    const uint8_t *c = s->control;
    if (s->stage == 5 && s->control_size > 0xbb) {
        s->cs.push_words = c[0xa9], s->cs.ubo = c[0xb1], s->cs.ssbo = c[0xb2], s->cs.tex = c[0xb3];
        s->cs.sep_tex = c[0xb4], s->cs.sep_smp = c[0xb5], s->cs.img = c[0xb6];
    }
}

// A shader whose interface reads bank 1 (its own constants) and that has none reads zeros there: a jump table of
// zeros, a colour of 0 (docs/dev/symptoms.md). Counted, and said once per shader.
static void bank1_check(const VkShader *s) {
    int reads = 0;
    for (int i = 0; i < s->nbind; i++)
        reads |= (s->bind[i].kind == VKB_UNIFORM_BANK || s->bind[i].kind == VKB_BANK_WORDS) && s->bind[i].bank == 1;
    if (!reads) return;
    __atomic_add_fetch(&g_bank1, 1, __ATOMIC_RELAXED);
    if (s->c1) return;
    __atomic_add_fetch(&g_bank1_none, 1, __ATOMIC_RELAXED);
    rt_say("vk: shader %s (%s) reads bank 1, its own constants, and has none: it reads zeros there", s->key,
           STAGE[s->stage]);
}

// Looks for the translation in each folder of the list in order: its pack when the folder has one in use
// (vk_shader_pack.c), else its two files. 1 loaded, 0 refused, -1 none (why says).
static int load(VkShader *s, char *why, size_t cap) {
    char dirs[1024], path[1200];
    snprintf(dirs, sizeof dirs, "%s", g_vkcfg.shader_dirs ? g_vkcfg.shader_dirs : "");
    uint8_t key[32];
    vk_keys_shader_bytes(key, s->key);
    char *save = NULL;
    int di = -1;
    for (char *d = strtok_r(dirs, ";", &save); d; d = strtok_r(NULL, ";", &save)) {
        di++;   // the folder's place in the list, as vk_pack_open_all counts it
        uint8_t *packed = NULL;
        uint64_t npacked = 0;
        VkIface *f = malloc(sizeof *f);   // 3 KiB: not on a worker's small stack
        if (!f) return snprintf(why, cap, "out of host memory"), 0;
        int pr = vk_pack_get(di, key, &packed, &npacked, f, why, cap);
        if (pr == 1) {
            int ok = iface_apply(s, f, why, cap) && make_module(s, (uint32_t *)packed, npacked / 4, why, cap);
            free(packed), free(f);
            return ok;
        }
        if (pr < 0) rt_log("vk shader %.16s: its record in %s/shaders.pack cannot be read (%s): the loose files are read", s->key, d, why);
        uint64_t nspv, njson;
        snprintf(path, sizeof path, "%s/%s.spv", d, s->key);
        uint8_t *spv = plat_file_read(path, &nspv);
        if (!spv) {
            free(f);
            continue;
        }
        snprintf(path, sizeof path, "%s/%s.json", d, s->key);
        char *js = (char *)plat_file_read(path, &njson);
        int ok = js && vk_iface_from_json(f, js, njson, why, cap) && iface_apply(s, f, why, cap) &&
                 make_module(s, (uint32_t *)spv, nspv / 4, why, cap);
        if (!js) snprintf(why, cap, "%s.spv has no .json beside it in %s", s->key, d);
        free(spv), free(js), free(f);
        return ok;
    }
    snprintf(why, cap, "no translation in %s", g_vkcfg.shader_dirs ? g_vkcfg.shader_dirs : "(no shader folder)");
    return -1;
}

// Writes the shader's bytes for the translator and runs it on this one key. 1 when a translation now exists.
static int translate(VkShader *s) {
    char ctl[1200], code[1200], out[4096] = "";
    const char *dump = g_vkcfg.shader_dump, *first = g_vkcfg.shader_dirs;
    char outdir[1024];
    snprintf(outdir, sizeof outdir, "%s", first ? first : "");
    char *semi = strchr(outdir, ';');
    if (semi) *semi = 0;
    snprintf(ctl, sizeof ctl, "%s/%s.ctl", dump, s->key), snprintf(code, sizeof code, "%s/%s.code", dump, s->key);
    plat_mkdir_p(dump);
    if (!plat_file_exists(ctl)) plat_file_write(ctl, s->control, s->control_size);
    if (!plat_file_exists(code)) plat_file_write(code, s->code, s->code_size);
    char c1[1200];   // the shader's own constants: what the translator reads a jump table from
    snprintf(c1, sizeof c1, "%s/%s.c1", dump, s->key);
    if (s->c1_size && !plat_file_exists(c1)) plat_file_write(c1, s->c1, s->c1_size);
    const char *argv[] = {"uv", "run", "python", "tools/shaders/translate_all.py", "--shaders", dump, "--out", outdir,
                          "--flow-seeds", "0", "--only", s->key, NULL};
    uint64_t t0 = plat_now_ns();
    int rc = plat_process_run(argv, g_vkcfg.root, out, sizeof out);
    uint64_t ns = plat_now_ns() - t0;
    __atomic_add_fetch(&g_translate_ns, ns, __ATOMIC_RELAXED);
    // The survey tool can complete successfully while reporting an unsupported instruction for this key.
    char module[1200], metadata[1200];
    snprintf(module, sizeof module, "%s/%s.spv", outdir, s->key);
    snprintf(metadata, sizeof metadata, "%s/%s.json", outdir, s->key);
    int made = rc == 0 && plat_file_exists(module) && plat_file_exists(metadata);
    rt_log("vk shader %s: %s in %.2f s (exit %d)%s%s", s->key, made ? "translated at run time" : "translation failed",
           ns / 1e9, rc, made ? "" : ": ", made ? "" : out);
    return made;
}

static TrEntry *tr_of(VkShader *s) { return (TrEntry *)(s->tr ? s->tr : s); }   // VkShader is TrEntry's first field

// Loads translation t once, on any thread; one another thread is loading is waited for. 1 loaded, 0 refused (why
// says why), -1 no translation file: looked for again at the next use (a run-time translation may write one). ahead:
// LOAD_USE 0, or loaded by key before a front-end shader with it was used (LOAD_PREWARM by a pipeline made ahead,
// LOAD_PRELOAD by the start's preload); such a load leaves a key being translated alone.
// *already: it was loaded before this call.
static int tr_load(TrEntry *t, int ahead, int *already, char *why, size_t cap) {
    plat_mutex_lock(&g_lock);
    while (t->state == 3) plat_cond_wait(&g_loaded_cond, &g_lock);
    *already = t->state == 1;
    if (t->state == 1 || (ahead && t->translating)) {
        int r = t->state == 1 ? t->s.module != VK_NULL_HANDLE : -1;
        snprintf(why, cap, "%s", r < 0 ? "being translated" : t->s.missing ? t->s.missing : "");
        plat_mutex_unlock(&g_lock);
        return r;
    }
    t->state = 3;
    plat_mutex_unlock(&g_lock);
    uint64_t t0 = plat_now_ns();
    int r = load(&t->s, why, cap);
    uint64_t ns = plat_now_ns() - t0;
    if (r == 1 && ns > 2000000 && ahead != LOAD_PRELOAD)   // the preload's are counted, not logged one by one
        rt_log("vk shader %.16s: loading took %.1f ms%s", t->s.key, ns / 1e6, ahead ? " (ahead of its first use)" : "");
    // A refusal is said for each key asked ahead of its use, except the preload's, which asks for all of them: the
    // first eight are said, the rest counted (the device lacking a feature refuses many alike).
    static int said;
    if (r == 0 && ahead && (ahead != LOAD_PRELOAD || __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 8))
        rt_log("vk shader %.16s (%s), asked for ahead of its first use: it cannot be used: %s", t->s.key,
               STAGE[t->s.stage], why);
    plat_mutex_lock(&g_lock);
    if (r == 0) t->s.missing = strdup(why);
    if (r == 1) g_ahead += ahead != LOAD_USE;
    if (r >= 0) {
        g_loads[ahead]++, g_load_ns[ahead] += ns;
        if (ns > g_load_max_ns[ahead]) g_load_max_ns[ahead] = ns;
        g_preload_refused += r == 0 && ahead == LOAD_PRELOAD;
    }
    t->state = r < 0 ? 0 : 1;
    plat_cond_broadcast(&g_loaded_cond);
    plat_mutex_unlock(&g_lock);
    return r;
}

// Front-end shader e takes its loaded translation's fields; its own stay (id, constants, control section).
static void adopt(ShEntry *e, const TrEntry *t) {
    VkShader own = e->s;
    e->s = t->s;
    e->s.id = own.id, e->s.tid = own.tid, e->s.tr = own.tr;
    e->s.c1 = own.c1, e->s.c1_size = own.c1_size;
    e->s.control = own.control, e->s.code = own.code;
    e->s.control_size = own.control_size, e->s.code_size = own.code_size;
    e->s.missing = NULL, e->s.var = NULL, e->s.nvar = 0;   // the variants are the translation's (vk_shader_module)
    control_fields(&e->s), bank1_check(&e->s);
}

// Front-end shader e after its translation was looked for (r from tr_load). run: 0 no run-time translation, 1 one
// ran and failed, 2 one ran and succeeded.
static void settle(ShEntry *e, int r, int already, int run, const char *why) {
    if (r == 1) {
        adopt(e, tr_of(&e->s));
        __atomic_add_fetch(run == 2 ? &g_translated : &g_loaded, 1, __ATOMIC_RELAXED);
        if (already && !run) __atomic_add_fetch(&g_adopted, 1, __ATOMIC_RELAXED);
        return;
    }
    __atomic_add_fetch(&g_missing, 1, __ATOMIC_RELAXED);
    e->s.missing = strdup(why);
    const char *jobs = e->s.stage == 5 ? "dispatches" : "draws";
    if (run)
        rt_say("vk: shader %s (%s) cannot be used: %s. Its %s are skipped; inspect the translator report with `uv run python "
               "tools/shaders/translate_all.py --only %.16s`", e->s.key, STAGE[e->s.stage], why, jobs, e->s.key);
    else
        rt_say("vk: shader %s (%s) cannot be used: %s. Its %s are skipped%s", e->s.key, STAGE[e->s.stage], why, jobs,
               r < 0 ? " (vk-translate 1 translates missing shaders on a machine with the project's tools)" : "");
}

static void finish_load(ShEntry *e, int translated) {
    char why[512] = "";
    int already = 0;
    TrEntry *t = tr_of(&e->s);
    int r = tr_load(t, 0, &already, why, sizeof why);
    plat_mutex_lock(&g_lock);
    t->translating = 0;
    plat_mutex_unlock(&g_lock);
    settle(e, r, already, translated ? 2 : 1, why);
}

static void mark_translating(ShEntry *e) {
    plat_mutex_lock(&g_lock);
    tr_of(&e->s)->translating = 1;
    plat_mutex_unlock(&g_lock);
}

static void worker(void *arg) {
    (void)arg;
    plat_mutex_lock(&g_lock);
    while (!g_stop) {
        if (g_qhead == g_qtail) {
            plat_cond_wait(&g_cond, &g_lock);
            continue;
        }
        ShEntry *e = g_queue[g_qhead++ % 256];
        plat_mutex_unlock(&g_lock);
        int t = translate(&e->s);
        finish_load(e, t);
        __atomic_store_n(&e->state, 1, __ATOMIC_RELEASE);
        plat_mutex_lock(&g_lock);
    }
    plat_mutex_unlock(&g_lock);
}

VkShader *vk_shader_get(uint64_t id) {
    plat_mutex_lock(&g_lock);
    ShEntry *e = g_sh[bucket(id)];
    while (e && e->s.id != id) e = e->next;
    plat_mutex_unlock(&g_lock);
    if (!e) return NULL;
    int st = __atomic_load_n(&e->state, __ATOMIC_ACQUIRE);
    if (st == 1) return &e->s;
    if (st == 2) return NULL;   // the worker has it
    char why[512] = "";
    int already = 0;
    int r = tr_load(tr_of(&e->s), 0, &already, why, sizeof why);
    if (r < 0 && g_vkcfg.translate == 2) {
        mark_translating(e);
        finish_load(e, translate(&e->s));
    } else if (r < 0 && g_vkcfg.translate == 1 && g_qtail - g_qhead < 256) {
        rt_log("vk shader %s (%s) is not translated: translating it now; its %s are skipped until then", e->s.key,
               STAGE[e->s.stage], e->s.stage == 5 ? "dispatches" : "draws");
        e->state = 2;
        mark_translating(e);
        plat_mutex_lock(&g_lock);
        if (!g_worker) g_worker = plat_thread_start(worker, NULL, 1 << 20, "vk-translate");
        g_queue[g_qtail++ % 256] = e;
        plat_cond_signal(&g_cond);
        plat_mutex_unlock(&g_lock);
        return NULL;
    } else {
        settle(e, r, already, 0, why);
    }
    __atomic_store_n(&e->state, 1, __ATOMIC_RELEASE);
    return &e->s;
}

static VkShader *by_key(const char *key, int stage, int ahead) {
    if (!key || stage < 0 || stage > 5) return NULL;
    for (int i = 0; i < 64; i++)   // the name of its files: 64 lower-case hex digits and nothing else
        if (!((key[i] >= '0' && key[i] <= '9') || (key[i] >= 'a' && key[i] <= 'f'))) return NULL;
    if (key[64]) return NULL;
    plat_mutex_lock(&g_lock);
    TrEntry *t = translation(key, stage);
    plat_mutex_unlock(&g_lock);
    char why[512] = "";
    int already = 0;
    return tr_load(t, ahead, &already, why, sizeof why) == 1 ? &t->s : NULL;
}

VkShader *vk_shader_by_key(const char *key, int stage) { return by_key(key, stage, LOAD_PREWARM); }

int vk_shader_preload_one(const char *key, int stage) { return by_key(key, stage, LOAD_PRELOAD) != NULL; }

struct VkModVariant { VkSpirvChange c; VkShaderModule m; };

// A new module variant of translation s (its variant lock held): the interface's changes (vk_spirv.c), then the
// position's (vk_spirv_position.c). A variant that cannot be made is the shader's own module, or VK_NULL_HANDLE when the
// position had to move. A draw that needed XY can try again inside the viewport limits (vk_exec_draw.c).
static VkShaderModule make_variant(VkShader *s, const VkSpirvChange *c) {
    struct VkModVariant *v = realloc(s->var, (size_t)(s->nvar + 1) * sizeof *v);
    if (!v) return c->fix_position ? VK_NULL_HANDLE : s->module;
    s->var = v, v = &s->var[s->nvar++];
    v->c = *c, v->m = c->fix_position ? VK_NULL_HANDLE : s->module;
    char why[160] = "";
    size_t n = 0;
    uint32_t *w = vk_spirv_change(s->spv, s->nspv, c, &n, why, sizeof why);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, n * 4, w};
    VkResult r = w ? vkCreateShaderModule(g_vk.dev, &ci, NULL, &v->m) : VK_ERROR_UNKNOWN;
    if (r != VK_SUCCESS) {
        v->m = c->fix_position ? VK_NULL_HANDLE : s->module;
        rt_log("vk shader %.16s: no variant (demote in %#x out %#x, integer inputs %#x/%#x, position moved %u): %s; %s "
               "(report it)", s->key, c->demote_in, c->demote_out, c->uint_in, c->sint_in, c->fix_position,
               w ? vk_result_name(r) : why,
               c->fix_position & VK_POSITION_XY ? "retrying inside the viewport limits" :
               c->fix_position & VK_POSITION_Z ? "no usable depth conversion" : "its own module is used");
    } else {
        vk_name(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)v->m, "%s %.16s variant", STAGE[s->stage], s->key);
    }
    free(w);
    return v->m;
}

VkShaderModule vk_shader_module(VkShader *shader, const VkSpirvChange *c) {
    TrEntry *t = tr_of(shader);   // the variants are its translation's: one set for every shader with its key
    VkShader *s = &t->s;
    if (!s->spv || (!c->demote_in && !c->demote_out && !c->uint_in && !c->sint_in && !c->fix_position))
        return c->fix_position ? VK_NULL_HANDLE : s->module;
    plat_mutex_lock(&t->var_lock);
    VkShaderModule m = VK_NULL_HANDLE;
    int found = 0;   // a variant that could not be made is kept too (VK_NULL_HANDLE), so it is tried once
    for (int i = 0; i < s->nvar && !found; i++)
        if (!memcmp(&s->var[i].c, c, sizeof *c)) m = s->var[i].m, found = 1;
    if (!found) m = make_variant(s, c);
    plat_mutex_unlock(&t->var_lock);
    return m;
}

void vk_shader_stats(uint64_t *loaded, uint64_t *translated, uint64_t *missing, uint64_t *translate_ns) {
    *loaded = g_loaded, *translated = g_translated, *missing = g_missing, *translate_ns = g_translate_ns;
}

void vk_shader_stats_ahead(uint64_t *ahead, uint64_t *adopted) {
    *ahead = __atomic_load_n(&g_ahead, __ATOMIC_RELAXED), *adopted = __atomic_load_n(&g_adopted, __ATOMIC_RELAXED);
}

void vk_shader_destroy(void) {
    plat_mutex_lock(&g_lock);
    g_stop = 1;
    plat_cond_broadcast(&g_cond);
    plat_mutex_unlock(&g_lock);
    if (g_worker) plat_thread_join(g_worker), g_worker = NULL;
    uint64_t ntr = 0, usable = 0;
    for (int b = 0; b < BUCKETS; b++) {
        while (g_sh[b]) {   // a front-end shader owns only why it cannot be used: the rest is its translation's
            ShEntry *e = g_sh[b];
            g_sh[b] = e->next;
            free((void *)e->s.missing), free(e);
        }
        while (g_tr[b]) {
            TrEntry *t = g_tr[b];
            g_tr[b] = t->next;
            ntr++, usable += t->s.module != VK_NULL_HANDLE;
            if (t->s.module) vkDestroyShaderModule(g_vk.dev, t->s.module, NULL);
            for (int v = 0; v < t->s.nvar; v++)
                if (t->s.var[v].m && t->s.var[v].m != t->s.module) vkDestroyShaderModule(g_vk.dev, t->s.var[v].m, NULL);
            free(t->s.var), free(t->s.spv), free(t->s.bind), free((void *)t->s.missing), free(t);
        }
        while (g_prog[b]) {
            Prog *p = g_prog[b];
            g_prog[b] = p->next;
            free(p);
        }
    }
    g_ntr = 0;
    rt_log("vk shader: translation loads: %llu at first use (%.1f ms, longest %.1f ms; on the thread that draws), %llu by "
           "the pipelines made ahead (%.1f ms, longest %.1f ms), %llu by the preload at the start (%.1f ms, longest %.1f "
           "ms; %llu refused)", (unsigned long long)g_loads[LOAD_USE], g_load_ns[LOAD_USE] / 1e6,
           g_load_max_ns[LOAD_USE] / 1e6, (unsigned long long)g_loads[LOAD_PREWARM], g_load_ns[LOAD_PREWARM] / 1e6,
           g_load_max_ns[LOAD_PREWARM] / 1e6, (unsigned long long)g_loads[LOAD_PRELOAD], g_load_ns[LOAD_PRELOAD] / 1e6,
           g_load_max_ns[LOAD_PRELOAD] / 1e6, (unsigned long long)g_preload_refused);
    memset(g_loads, 0, sizeof g_loads), memset(g_load_ns, 0, sizeof g_load_ns), memset(g_load_max_ns, 0, sizeof g_load_max_ns);
    g_preload_refused = 0;
    rt_log("vk shader: %llu loaded, %llu translated at run time (%.1f s), %llu unusable; %llu read bank 1 (their own "
           "constants), %llu of them have none (read zeros: should be 0); translations: %llu loaded and usable of the "
           "%llu keys known, %llu loaded by key ahead of their first use, %llu shaders took one already loaded",
           (unsigned long long)g_loaded, (unsigned long long)g_translated, g_translate_ns / 1e9,
           (unsigned long long)g_missing, (unsigned long long)g_bank1, (unsigned long long)g_bank1_none,
           (unsigned long long)usable, (unsigned long long)ntr, (unsigned long long)g_ahead,
           (unsigned long long)g_adopted);
}
