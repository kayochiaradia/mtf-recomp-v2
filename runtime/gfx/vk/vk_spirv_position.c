// Position changes at the last stage before rasterisation. The XY variant takes a pushed viewport
// correction. The Z variant converts clip depth and needs no push block or particular viewport.
// doc: docs/dev/reference/vk-caps.md#viewport-limits
//
// NVN takes viewports past a Vulkan device's limits; the game's shadow passes zoom part of the sun's view with them
// (54,391 x 59,492 at the stadium's walk-on, 2026-12-10). Such a viewport is drawn as the render target's
// own extent and each vertex is moved so that its window position is the one the game's viewport gives (vk_viewport.c):
//   x' = x k.x + w k.z,   y' = y k.y + w k.w
// The program that fans each caster out by its viewport mask does it from a binding of its own (sm86's
// passthrough_main); this file gives the same to any other program, in the pipelines that need it only (the key's
// vp_fix: a draw past the limits): a push-constant block { vec4 k; } at offset 0, applied to the position as the vertex
// leaves the stage, before each OpReturn of the entry point (vertex, tessellation evaluation) or before each
// OpEmitVertex / OpEmitStreamVertex (geometry). The stage draws into viewport 0 only (one writing ViewportIndex is
// refused), so one vec4 is enough. The rest of the module is left as it was; the rewrite follows SPIR-V 1.6 (from 1.4
// the entry point's interface names every global variable it uses, the new one too).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

enum {
    OP_ENTRY_POINT = 15, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22, OP_TYPE_VECTOR = 23, OP_TYPE_STRUCT = 30,
    OP_TYPE_POINTER = 32, OP_CONSTANT = 43, OP_FUNCTION = 54, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62,
    OP_ACCESS_CHAIN = 65, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, OP_VECTOR_SHUFFLE = 79,
    OP_EXTRACT = 81, OP_INSERT = 82, OP_FADD = 129,
    OP_FMUL = 133, OP_EMIT_VERTEX = 218, OP_EMIT_STREAM_VERTEX = 220, OP_RETURN = 253,
};
enum { SC_OUTPUT = 3, SC_PUSH_CONSTANT = 9 };
enum { DEC_BLOCK = 2, DEC_BUILTIN = 11, DEC_OFFSET = 35, BI_POSITION = 0, BI_VIEWPORT_INDEX = 10 };
enum { EM_VERTEX = 0, EM_TESS_EVAL = 2, EM_GEOMETRY = 3 };

static int is_annotation(uint32_t op) { return (op >= 71 && op <= 75) || op == 332 || op == 5632 || op == 5633; }
static int is_type(uint32_t op) { return op >= 19 && op <= 39; }   // OpTypeVoid .. OpTypeForwardPointer

typedef struct {
    uint32_t bound, version;
    uint32_t *member_pos;      // per struct type: 1 + its Position member; 0 none
    uint32_t *int_val;         // per OpConstant of a 32-bit integer type: its value + 1
    uint32_t *ptr_to;          // per OpTypePointer: its pointee
    uint8_t *flags;            // per id: F_* below
    uint32_t f32, v4, v2, i32; // the module's float, vec4, vec2 and 32-bit integer types (0: none)
    uint32_t ptr_out_v4;       // OpTypePointer Output vec4 (0: none)
    uint32_t out_var, member;  // the output variable with the position, its member (when not plain)
    int plain;                 // the position is a variable of its own, not a member of a gl_PerVertex block
    int entries, writes_vpi, push_consts;
    uint32_t model, entry_fn;
    size_t entry_at, annot_end, first_type, first_fn;
} Pos;
enum { F_INT_TYPE = 1, F_POS_VAR = 2, F_VPI = 4 };

static void scan(Pos *p, const uint32_t *w, size_t n) {
    for (size_t k = 5; k < n && !p->first_fn; k += w[k] >> 16) {
        uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
        const uint32_t *i = w + k;
        if (op == OP_FUNCTION) {
            p->first_fn = k;
            break;
        }
        if (is_annotation(op)) p->annot_end = k + len;
        if (is_type(op) && !p->first_type) p->first_type = k;
        if (op == OP_ENTRY_POINT && len >= 3) {
            p->entries++, p->model = i[1], p->entry_fn = i[2], p->entry_at = k;
        } else if (op == OP_DECORATE && len >= 4 && i[2] == DEC_BUILTIN && i[1] < p->bound) {
            p->flags[i[1]] |= i[3] == BI_POSITION ? F_POS_VAR : i[3] == BI_VIEWPORT_INDEX ? F_VPI : 0;
        } else if (op == OP_MEMBER_DECORATE && len >= 5 && i[3] == DEC_BUILTIN && i[1] < p->bound) {
            if (i[4] == BI_POSITION) p->member_pos[i[1]] = i[2] + 1;
            if (i[4] == BI_VIEWPORT_INDEX) p->flags[i[1]] |= F_VPI;
        } else if (op == OP_TYPE_FLOAT && len >= 3 && i[2] == 32) {
            if (!p->f32) p->f32 = i[1];
        } else if (op == OP_TYPE_INT && len >= 4 && i[2] == 32 && i[1] < p->bound) {
            p->flags[i[1]] |= F_INT_TYPE;
            if (!p->i32) p->i32 = i[1];
        } else if (op == OP_TYPE_VECTOR && len >= 4 && p->f32 && i[2] == p->f32) {
            if (i[3] == 4 && !p->v4) p->v4 = i[1];
            if (i[3] == 2 && !p->v2) p->v2 = i[1];
        } else if (op == OP_TYPE_POINTER && len >= 4 && i[1] < p->bound) {
            p->ptr_to[i[1]] = i[3];
            if (i[2] == SC_OUTPUT && p->v4 && i[3] == p->v4 && !p->ptr_out_v4) p->ptr_out_v4 = i[1];
        } else if (op == OP_CONSTANT && len == 4 && i[1] < p->bound && i[2] < p->bound && (p->flags[i[1]] & F_INT_TYPE)) {
            p->int_val[i[2]] = i[3] + 1;
        } else if (op == OP_VARIABLE && len >= 4 && i[1] < p->bound && i[2] < p->bound) {
            uint32_t to = p->ptr_to[i[1]];
            if (i[3] == SC_PUSH_CONSTANT) p->push_consts++;
            if (i[3] != SC_OUTPUT) continue;
            if ((p->flags[i[2]] & F_VPI) || (to < p->bound && (p->flags[to] & F_VPI))) p->writes_vpi = 1;
            if (p->flags[i[2]] & F_POS_VAR) p->out_var = i[2], p->plain = 1;
            else if (to < p->bound && p->member_pos[to]) p->out_var = i[2], p->member = p->member_pos[to] - 1;
        }
    }
}

typedef struct { uint32_t *o; size_t n, cap; int ok; } Out;

static void put(Out *o, const uint32_t *w, size_t count) {
    if (!o->ok) return;
    if (o->n + count > o->cap) {
        size_t c = o->cap ? o->cap * 2 : 1024;
        while (c < o->n + count) c *= 2;
        uint32_t *b = realloc(o->o, c * 4);
        if (!b) {
            o->ok = 0;
            return;
        }
        o->o = b, o->cap = c;
    }
    memcpy(o->o + o->n, w, count * 4);
    o->n += count;
}

// The integer constant v: the module's own when it has one, else a new one appended to the new declarations.
static uint32_t int_const(Pos *p, Out *decl, uint32_t v) {
    for (uint32_t id = 1; id < p->bound; id++)
        if (p->int_val[id] == v + 1) return id;
    uint32_t id = p->bound++, c[4] = {4u << 16 | OP_CONSTANT, p->i32, id, v};
    put(decl, c, 4);
    p->int_val[id] = v + 1;
    return id;
}

typedef struct { uint32_t pc_var, ptr_pc_v4, zero, member, half; } Correction;

// A viewport correction preserves both Z and W.
static uint32_t move_xy(Pos *p, Out *o, const Correction *u, uint32_t pos) {
    uint32_t kc = p->bound++, k = p->bound++, xy = p->bound++, ww = p->bound++, kxy = p->bound++;
    uint32_t kzw = p->bound++, m1 = p->bound++, m2 = p->bound++, s = p->bound++, nv = p->bound++;
    const uint32_t code[] = {
        5u << 16 | OP_ACCESS_CHAIN, u->ptr_pc_v4, kc, u->pc_var, u->zero,
        4u << 16 | OP_LOAD, p->v4, k, kc,
        7u << 16 | OP_VECTOR_SHUFFLE, p->v2, xy, pos, pos, 0, 1,
        7u << 16 | OP_VECTOR_SHUFFLE, p->v2, ww, pos, pos, 3, 3,
        7u << 16 | OP_VECTOR_SHUFFLE, p->v2, kxy, k, k, 0, 1,
        7u << 16 | OP_VECTOR_SHUFFLE, p->v2, kzw, k, k, 2, 3,
        5u << 16 | OP_FMUL, p->v2, m1, xy, kxy,
        5u << 16 | OP_FMUL, p->v2, m2, ww, kzw,
        5u << 16 | OP_FADD, p->v2, s, m1, m2,
        9u << 16 | OP_VECTOR_SHUFFLE, p->v4, nv, s, pos, 0, 1, 4, 5,
    };
    put(o, code, sizeof code / 4);
    return nv;
}

// The console clips against -W..W. Vulkan's default clips against 0..W. Convert Z before the
// perspective divide, preserving XY, W, the shader's varyings and every user clip distance.
// doc: docs/dev/reference/vk-caps.md#clip-depth
static uint32_t move_z(Pos *p, Out *o, const Correction *u, uint32_t pos) {
    uint32_t z = p->bound++, w = p->bound++, sum = p->bound++, depth = p->bound++, fixed = p->bound++;
    const uint32_t code[] = {
        5u << 16 | OP_EXTRACT, p->f32, z, pos, 2,
        5u << 16 | OP_EXTRACT, p->f32, w, pos, 3,
        5u << 16 | OP_FADD, p->f32, sum, z, w,
        5u << 16 | OP_FMUL, p->f32, depth, sum, u->half,
        6u << 16 | OP_INSERT, p->v4, fixed, depth, pos, 2,
    };
    put(o, code, sizeof code / 4);
    return fixed;
}

static void fix_here(Pos *p, Out *o, const Correction *u) {
    uint32_t at = p->out_var;
    if (!p->plain) {
        at = p->bound++;
        uint32_t ac[5] = {5u << 16 | OP_ACCESS_CHAIN, p->ptr_out_v4, at, p->out_var, u->member};
        put(o, ac, 5);
    }
    uint32_t pos = p->bound++;
    uint32_t load[4] = {4u << 16 | OP_LOAD, p->v4, pos, at};
    put(o, load, 4);
    if (u->pc_var) pos = move_xy(p, o, u, pos);
    if (u->half) pos = move_z(p, o, u, pos);
    uint32_t store[3] = {3u << 16 | OP_STORE, at, pos};
    put(o, store, 3);
}

// Why the module cannot take the correction; NULL when it can.
static const char *refusal(const Pos *p, unsigned fixes) {
    if (p->entries != 1) return "not exactly one entry point";
    if (p->model != EM_VERTEX && p->model != EM_TESS_EVAL && p->model != EM_GEOMETRY)
        return "not a vertex, tessellation evaluation or geometry program";
    if (!p->first_fn) return "no function";
    if ((fixes & VK_POSITION_XY) && p->writes_vpi)
        return "it writes a viewport index (only viewport 0's correction is pushed)";
    if (!p->f32 || !p->v4) return "no vec4 type";
    if (!p->out_var) return "no position output";
    if ((fixes & VK_POSITION_XY) && p->push_consts) return "it has push constants of its own";
    return NULL;
}

// Reserve the ids up front so the decorations can name the block. A depth conversion alone only
// needs 0.5 and a way to access the output position, even with multiple viewports or an existing block.
static void declare(Pos *p, Out *decl, Correction *u, uint32_t *blk, unsigned fixes) {
    if (fixes & VK_POSITION_Z) {
        u->half = p->bound++;
        uint32_t half[4] = {4u << 16 | OP_CONSTANT, p->f32, u->half, 0x3f000000u};
        put(decl, half, 4);
    }
    if (!p->i32 && (!p->plain || (fixes & VK_POSITION_XY))) {
        uint32_t t[4] = {4u << 16 | OP_TYPE_INT, p->i32 = p->bound++, 32, 1};
        put(decl, t, 4);
    }
    if (!p->plain) u->member = int_const(p, decl, p->member);
    if (!p->plain && !p->ptr_out_v4) {
        uint32_t t[4] = {4u << 16 | OP_TYPE_POINTER, p->ptr_out_v4 = p->bound++, SC_OUTPUT, p->v4};
        put(decl, t, 4);
    }
    if (!(fixes & VK_POSITION_XY)) return;
    if (!p->v2) {
        uint32_t t[4] = {4u << 16 | OP_TYPE_VECTOR, p->v2 = p->bound++, p->f32, 2};
        put(decl, t, 4);
    }
    u->zero = int_const(p, decl, 0);
    *blk = p->bound++;
    uint32_t ptr_blk = p->bound++;
    u->ptr_pc_v4 = p->bound++, u->pc_var = p->bound++;
    const uint32_t d[] = {
        3u << 16 | OP_TYPE_STRUCT, *blk, p->v4,
        4u << 16 | OP_TYPE_POINTER, ptr_blk, SC_PUSH_CONSTANT, *blk,
        4u << 16 | OP_TYPE_POINTER, u->ptr_pc_v4, SC_PUSH_CONSTANT, p->v4,
        4u << 16 | OP_VARIABLE, ptr_blk, u->pc_var, SC_PUSH_CONSTANT,
    };
    put(decl, d, sizeof d / 4);
}

// doc: docs/dev/reference/vk-caps.md#viewport-limits
uint32_t *vk_spirv_fix_position(const uint32_t *w, size_t n, unsigned fixes, size_t *out_n, char *why, size_t cap) {
    *out_n = 0;
    if (!fixes || (fixes & ~(VK_POSITION_XY | VK_POSITION_Z)))
        return snprintf(why, cap, "invalid position fix"), NULL;
    if (n < 5 || w[0] != 0x07230203) return snprintf(why, cap, "not a SPIR-V module"), NULL;
    for (size_t k = 5; k < n;) {
        uint32_t len = w[k] >> 16;
        if (!len || k + len > n) return snprintf(why, cap, "SPIR-V instruction %zu is cut", k), NULL;
        k += len;
    }
    Pos p = {.bound = w[3], .version = w[1]};
    size_t ids = (size_t)w[3] + 64;   // room for the new declarations' ids
    p.member_pos = calloc(ids, 4), p.int_val = calloc(ids, 4), p.ptr_to = calloc(ids, 4), p.flags = calloc(ids, 1);
    Out o = {NULL, 0, 0, 1}, decl = {NULL, 0, 0, 1};
    const char *no = !p.member_pos || !p.int_val || !p.ptr_to || !p.flags ? "out of memory" : NULL;
    if (!no) scan(&p, w, n), no = refusal(&p, fixes);
    int sites = 0;
    if (!no) {
        Correction u = {0};
        uint32_t blk = 0;
        declare(&p, &decl, &u, &blk, fixes);
        const uint32_t deco[8] = {3u << 16 | OP_DECORATE, blk, DEC_BLOCK, 5u << 16 | OP_MEMBER_DECORATE, blk, 0,
                                  DEC_OFFSET, 0};
        size_t deco_at = p.annot_end ? p.annot_end : p.first_type ? p.first_type : p.first_fn;
        put(&o, w, 5);
        uint32_t fn = 0;
        for (size_t k = 5; k < n && o.ok;) {
            uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
            const uint32_t *i = w + k;
            if (blk && k == deco_at) put(&o, deco, 8);
            if (k == p.first_fn) put(&o, decl.o, decl.n), o.ok = o.ok && decl.ok;
            if (op == OP_FUNCTION) fn = i[2];
            int vertex_out = p.model == EM_GEOMETRY ? op == OP_EMIT_VERTEX || op == OP_EMIT_STREAM_VERTEX
                                                    : op == OP_RETURN && fn == p.entry_fn;
            if (vertex_out) fix_here(&p, &o, &u), sites++;
            if (u.pc_var && k == p.entry_at && p.version >= 0x00010400) {   // the interface names the block too
                uint32_t head = (len + 1) << 16 | OP_ENTRY_POINT;
                put(&o, &head, 1), put(&o, i + 1, len - 1), put(&o, &u.pc_var, 1);
            } else {
                put(&o, i, len);
            }
            k += len;
        }
        if (!o.ok) no = "out of memory";
        else if (!sites) no = "no place where a vertex leaves the stage";
    }
    free(p.member_pos), free(p.int_val), free(p.ptr_to), free(p.flags), free(decl.o);
    if (no) return snprintf(why, cap, "%s", no), free(o.o), NULL;
    o.o[3] = p.bound;
    *out_n = o.n;
    return o.o;
}
