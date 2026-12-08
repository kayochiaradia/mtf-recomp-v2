// Translated shaders by key, and the programs that group them. doc: docs/dev/reference/vk-shaders.md
//
// The front end names every shader by its key (sha256 of control and code). The translation (sm86/, run ahead by
// tools/shaders/translate_all.py) leaves <key>.spv and <key>.json (sm86-interface.md) in a shader folder; the back end
// loads both on first use, checks the description's needs against the capability table, renumbers the module's
// bindings into its stage's range of the pipeline's one descriptor set (VK_STAGE_BINDINGS per stage) and makes the
// module. A key found in no folder is translated on a dev machine (vk-translate): the shader's bytes are written to the
// dump folder and the same tool runs on that one key, on a worker thread (the draws that need it are skipped and
// logged until it is ready) or at once (replays: the picture of a frame does not depend on timing).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/json.h"
#include "base/mem_account.h"
#include "vk_int.h"

#if defined(_WIN32)
#define strtok_r strtok_s   // the same contract in the Windows C library
#endif

typedef struct ShEntry {
    VkShader s;
    int state;                 // 0 not looked up, 1 loaded or refused, 2 translating
    struct ShEntry *next;
} ShEntry;
typedef struct Prog { uint64_t serial; uint32_t mask; uint64_t shader[8]; int alive; struct Prog *next; } Prog;

enum { BUCKETS = 4096 };
static ShEntry *g_sh[BUCKETS];
static Prog *g_prog[BUCKETS];
static PlatMutex g_lock;         // both tables; the translation queue
static PlatCond g_cond;
static uint64_t g_loaded, g_translated, g_missing, g_translate_ns;
static uint64_t g_bank1, g_bank1_none;   // loaded shaders that read bank 1; those of them with no constants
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

void vk_shader_note(const GfxShader *g) {
    ShEntry *e = calloc(1, sizeof *e);
    e->s.id = g->id, e->s.stage = g->stage, e->s.control = g->control, e->s.code = g->code;
    e->s.code_size = g->code_size, e->s.control_size = g->control_size;
    e->s.c1 = g->c1, e->s.c1_size = g->c1_size;   // kept by the front end (nvn-objects.md#programs)
    for (int i = 0; i < 32; i++) snprintf(e->s.key + 2 * i, 3, "%02x", g->key[i]);
    plat_mutex_lock(&g_lock);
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

static int check_needs(VkShader *s, const Json *needs, char *why, size_t cap) {
    for (const Json *n = needs ? needs->child : NULL; n; n = n->next) {
        if (n->kind != JSON_STRING) continue;
        int ok = vk_caps_need(&g_vk.caps, n->str, VKSTAGE[s->stage]);
        if (!strcmp(n->str, "warp32")) s->warp32 = 1;
        if (ok == 0) return snprintf(why, cap, "the GPU lacks %s for this %s shader", n->str, STAGE[s->stage]), 0;
        if (ok < 0) rt_log("vk shader %.12s: need %s is not in the capability table: left to the driver", s->key, n->str);
    }
    return 1;
}

static uint32_t hexnum(const Json *v) {
    if (!v) return 0;
    if (v->kind == JSON_NUMBER) return (uint32_t)v->num;
    return v->kind == JSON_STRING ? (uint32_t)strtoul(v->str, NULL, 0) : 0;
}

static int parse_json(VkShader *s, const char *text, size_t n, char *why, size_t cap) {
    Json *j = json_parse(text, n, why, cap);
    if (!j) return 0;
    int ok = 0;
    const char *stage = json_str(j, "stage");
    if (json_int(j, "format", 0) != 1) snprintf(why, cap, "interface format %ld (this back end reads 1)", json_int(j, "format", 0));
    else if (!stage || strcmp(stage, STAGE_JSON[s->stage])) snprintf(why, cap, "stage %s, the front end says %s", stage, STAGE[s->stage]);
    else ok = 1;
    const Json *b = json_get(j, "bindings");
    int nb = 0;
    for (const Json *c = b ? b->child : NULL; c; c = c->next) nb++;
    if (ok && nb > VK_STAGE_BINDINGS) snprintf(why, cap, "%d bindings (at most %d a stage)", nb, VK_STAGE_BINDINGS), ok = 0;
    s->bind = calloc(nb ? (size_t)nb : 1, sizeof *s->bind);
    for (const Json *c = b ? b->child : NULL; ok && c; c = c->next) ok = parse_binding(c, &s->bind[s->nbind++], why, cap);
    const Json *st = json_get(j, "state");
    s->outputs_mask = hexnum(json_get(st, "targets_mask"));
    s->writes_depth = json_bool(st, "writes_depth"), s->kills = json_bool(st, "kills");
    const Json *wg = json_get(st, "workgroup");
    for (const Json *c = wg ? wg->child : NULL; c && wg; c = c->next) s->workgroup[c == wg->child ? 0 : c == wg->child->next ? 1 : 2] = (uint32_t)c->num;
    s->shared_bytes = (uint32_t)json_int(st, "shared_bytes", 0);
    const char *topo = json_str(st, "input_topology");
    s->gs_input = !topo ? -1 : !strcmp(topo, "points") ? 0 : !strncmp(topo, "lines", 5) ? 1 : 4;
    s->layer_is_viewport = json_bool(st, "layer_is_viewport");
    const Json *io = json_get(j, "io");
    const Json *in = json_get(io, "inputs");
    for (const Json *c = in ? in->child : NULL; c; c = c->next) {
        long g = json_int(c, "generic", -1);
        if (g >= 0 && g < 32) s->inputs_mask |= 1u << g;
    }
    const Json *out = json_get(io, "outputs");
    for (const Json *c = out ? out->child : NULL; c; c = c->next) {
        long g = json_int(c, "generic", -1);
        if (g >= 0 && g < 32) s->outputs_generic |= 1u << g;
    }
    s->passthrough = s->stage == 2 && json_bool(st, "passthrough");
    if (ok) ok = check_needs(s, json_get(j, "needs"), why, cap);
    json_free(j);
    return ok;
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
    if (s->stage <= 1 || s->passthrough) {   // kept for the pipeline variants (vk_spirv.c)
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

static int load(VkShader *s, char *why, size_t cap) {
    char dirs[1024], path[1200];
    snprintf(dirs, sizeof dirs, "%s", g_vkcfg.shader_dirs ? g_vkcfg.shader_dirs : "");
    char *save = NULL;
    for (char *d = strtok_r(dirs, ";", &save); d; d = strtok_r(NULL, ";", &save)) {
        uint64_t nspv, njson;
        snprintf(path, sizeof path, "%s/%s.spv", d, s->key);
        uint8_t *spv = plat_file_read(path, &nspv);
        if (!spv) continue;
        snprintf(path, sizeof path, "%s/%s.json", d, s->key);
        char *js = (char *)plat_file_read(path, &njson);
        int ok = js && parse_json(s, js, njson, why, cap) && make_module(s, (uint32_t *)spv, nspv / 4, why, cap);
        if (!js) snprintf(why, cap, "%s.spv has no .json beside it in %s", s->key, d);
        free(spv), free(js);
        if (ok) control_fields(s), bank1_check(s);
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
    rt_log("vk shader %s: translated at run time in %.2f s (exit %d)%s%s", s->key, ns / 1e9, rc, rc ? ": " : "",
           rc ? out : "");
    return rc == 0;
}

static void finish_load(ShEntry *e, int translated) {
    char why[512] = "";
    int r = load(&e->s, why, sizeof why);
    if (r == 1) {
        __atomic_add_fetch(translated ? &g_translated : &g_loaded, 1, __ATOMIC_RELAXED);
    } else {
        __atomic_add_fetch(&g_missing, 1, __ATOMIC_RELAXED);
        e->s.missing = strdup(why);
        rt_say("vk: shader %s (%s) cannot be used: %s. Its draws are skipped; translate it with `uv run python "
               "tools/shaders/translate_all.py --only %.16s`", e->s.key, STAGE[e->s.stage], why, e->s.key);
    }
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
    uint64_t t0 = plat_now_ns();
    int r = load(&e->s, why, sizeof why);
    if (r == 1) {
        g_loaded++;
        if (plat_now_ns() - t0 > 2000000)
            rt_log("vk shader %.16s: loading took %.1f ms", e->s.key, (plat_now_ns() - t0) / 1e6);
    } else if (r < 0 && g_vkcfg.translate == 2) {
        finish_load(e, translate(&e->s));
    } else if (r < 0 && g_vkcfg.translate == 1 && g_qtail - g_qhead < 256) {
        rt_log("vk shader %s (%s) is not translated: translating it now; its draws are skipped until then", e->s.key,
               STAGE[e->s.stage]);
        e->state = 2;
        plat_mutex_lock(&g_lock);
        if (!g_worker) g_worker = plat_thread_start(worker, NULL, 1 << 20, "vk-translate");
        g_queue[g_qtail++ % 256] = e;
        plat_cond_signal(&g_cond);
        plat_mutex_unlock(&g_lock);
        return NULL;
    } else {
        g_missing++;
        e->s.missing = strdup(why);
        rt_say("vk: shader %s (%s) cannot be used: %s. Its draws are skipped%s", e->s.key, STAGE[e->s.stage], why,
               r < 0 ? " (vk-translate 1 translates missing shaders on a machine with the project's tools)" : "");
    }
    e->state = 1;
    return &e->s;
}

struct VkModVariant { VkSpirvChange c; VkShaderModule m; };

VkShaderModule vk_shader_module(VkShader *s, const VkSpirvChange *c) {
    if (!s->spv || (!c->demote_in && !c->demote_out && !c->uint_in && !c->sint_in)) return s->module;
    for (int i = 0; i < s->nvar; i++)
        if (!memcmp(&s->var[i].c, c, sizeof *c)) return s->var[i].m;
    struct VkModVariant *v = realloc(s->var, (size_t)(s->nvar + 1) * sizeof *v);
    if (!v) return s->module;
    s->var = v, v = &s->var[s->nvar++];
    v->c = *c, v->m = s->module;
    char why[160] = "";
    size_t n = 0;
    uint32_t *w = vk_spirv_change(s->spv, s->nspv, c, &n, why, sizeof why);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, n * 4, w};
    VkResult r = w ? vkCreateShaderModule(g_vk.dev, &ci, NULL, &v->m) : VK_ERROR_UNKNOWN;
    if (r != VK_SUCCESS) {
        v->m = s->module;
        rt_log("vk shader %.16s: no variant (demote in %#x out %#x, integer inputs %#x/%#x): %s; its own module is used "
               "(report it)", s->key, c->demote_in, c->demote_out, c->uint_in, c->sint_in,
               w ? vk_result_name(r) : why);
    } else {
        vk_name(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)v->m, "%s %.16s variant", STAGE[s->stage], s->key);
    }
    free(w);
    return v->m;
}

void vk_shader_stats(uint64_t *loaded, uint64_t *translated, uint64_t *missing, uint64_t *translate_ns) {
    *loaded = g_loaded, *translated = g_translated, *missing = g_missing, *translate_ns = g_translate_ns;
}

void vk_shader_destroy(void) {
    plat_mutex_lock(&g_lock);
    g_stop = 1;
    plat_cond_broadcast(&g_cond);
    plat_mutex_unlock(&g_lock);
    if (g_worker) plat_thread_join(g_worker), g_worker = NULL;
    for (int b = 0; b < BUCKETS; b++) {
        while (g_sh[b]) {
            ShEntry *e = g_sh[b];
            g_sh[b] = e->next;
            if (e->s.module) vkDestroyShaderModule(g_vk.dev, e->s.module, NULL);
            for (int v = 0; v < e->s.nvar; v++)
                if (e->s.var[v].m && e->s.var[v].m != e->s.module) vkDestroyShaderModule(g_vk.dev, e->s.var[v].m, NULL);
            free(e->s.var), free(e->s.spv), free(e->s.bind), free((void *)e->s.missing), free(e);
        }
        while (g_prog[b]) {
            Prog *p = g_prog[b];
            g_prog[b] = p->next;
            free(p);
        }
    }
    rt_log("vk shader: %llu loaded, %llu translated at run time (%.1f s), %llu unusable; %llu read bank 1 (their own "
           "constants), %llu of them have none (read zeros: should be 0)", (unsigned long long)g_loaded,
           (unsigned long long)g_translated, g_translate_ns / 1e9, (unsigned long long)g_missing,
           (unsigned long long)g_bank1, (unsigned long long)g_bank1_none);
}
