// Pipeline variants of a translated module: changes to a stage's interface that depend on what a pipeline is made
// with, which one translation per shader cannot know. doc: docs/dev/reference/vk-pipelines.md#module-variants
//
// - demote: generic inputs and outputs (by Location) become private variables. A passthrough geometry program copies
//   all 32 generics (sm86/glsl/translate.py passthrough_main); Vulkan wants every input written by the stage before
//   (VUID-RuntimeSpirv-OpEntryPoint-08743) and no more than maxGeometryInput/OutputComponents of them (06272). A
//   demoted input reads an undefined value, as a generic the previous stage did not write does on the console.
// - integer inputs: a vertex attribute with an integer format must be read by an integer input
//   (VUID-VkGraphicsPipelineCreateInfo-Input-08733). The translation declares every input vec4 and reinterprets the
//   bits, the console handing the program the attribute's 32-bit words; the input is retyped and each load bitcast
//   back to float, so the program gets the same bits on every vendor.
// Only the forms the translation emits are rewritten (variables, access chains, loads, stores); any other use of a
// changed variable refuses the variant, and the caller keeps the unchanged module (vk_shader_module logs it).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

enum {
    OP_ENTRY_POINT = 15, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22, OP_TYPE_VECTOR = 23, OP_TYPE_POINTER = 32,
    OP_FUNCTION = 54, OP_FUNCTION_CALL = 57, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62, OP_COPY_MEMORY = 63,
    OP_ACCESS_CHAIN = 65, OP_IN_BOUNDS_ACCESS_CHAIN = 66, OP_PTR_ACCESS_CHAIN = 67, OP_DECORATE = 71,
    OP_COPY_OBJECT = 83, OP_BITCAST = 124, OP_SELECT = 169, OP_PHI = 245, OP_DECORATE_ID = 332,
    OP_DECORATE_STRING = 5632,
};
enum { SC_INPUT = 1, SC_OUTPUT = 3, SC_PRIVATE = 6, DEC_LOCATION = 30 };
enum { K_NONE, K_DEMOTE, K_UINT, K_SINT };

typedef struct {
    uint32_t bound;
    int32_t *loc;              // per id: its Location decoration, -1 none
    uint8_t *kind;             // per id: K_* of a changed variable and of the pointers derived from it
    uint32_t *newty;           // per id: the changed variable's or access chain's new pointer type; a load's int type
    uint32_t *newid;           // per id: an integer load's own result (the original id becomes its bitcast)
    uint32_t *ptr_sc, *ptr_to; // per id: OpTypePointer's storage class and pointee (ptr_to 0: not a pointer type)
    uint32_t *vec_of, *vec_n;  // per id: OpTypeVector's component type and count
    uint32_t *f32, *i32;       // per id: 1 for OpTypeFloat 32; OpTypeInt 32: 1 unsigned, 2 signed
    uint32_t *types;           // the new type instructions, in order
    size_t ntypes, captypes;
    size_t var[96];            // the changed variables' instructions (word offsets)
    int nvar;
} Sp;

static int push(uint32_t **buf, size_t *n, size_t *cap, const uint32_t *w, size_t count) {
    if (*n + count > *cap) {
        size_t c = *cap ? *cap * 2 : 256;
        while (c < *n + count) c *= 2;
        uint32_t *b = realloc(*buf, c * 4);
        if (!b) return 0;
        *buf = b, *cap = c;
    }
    memcpy(*buf + *n, w, count * 4);
    *n += count;
    return 1;
}

static uint32_t add_type(Sp *p, uint32_t op, uint32_t a, uint32_t b) {   // OpType<op> id a b
    uint32_t id = p->bound++, w[4] = {4u << 16 | op, id, a, b};
    return push(&p->types, &p->ntypes, &p->captypes, w, 4) ? id : 0;
}

// The 32-bit integer type of signedness sgn (0 unsigned, 1 signed), a new one when the module has none.
static uint32_t int_type(Sp *p, int sgn) {
    for (uint32_t id = 1; id < p->bound; id++)
        if (p->i32[id] == (uint32_t)sgn + 1) return id;
    uint32_t id = add_type(p, OP_TYPE_INT, 32, (uint32_t)sgn);
    if (id) p->i32[id] = (uint32_t)sgn + 1;
    return id;
}

// The integer counterpart of a 32-bit float scalar or vector type; 0 for any other type.
static uint32_t int_of(Sp *p, uint32_t ty, int sgn) {
    if (p->f32[ty]) return int_type(p, sgn);
    if (!p->vec_n[ty] || !p->f32[p->vec_of[ty]]) return 0;
    uint32_t it = int_type(p, sgn);
    for (uint32_t id = 1; it && id < p->bound; id++)
        if (p->vec_n[id] == p->vec_n[ty] && p->vec_of[id] == it) return id;
    uint32_t id = it ? add_type(p, OP_TYPE_VECTOR, it, p->vec_n[ty]) : 0;
    if (id) p->vec_of[id] = it, p->vec_n[id] = p->vec_n[ty];
    return id;
}

static uint32_t ptr_type(Sp *p, uint32_t sc, uint32_t to) {
    for (uint32_t id = 1; id < p->bound; id++)
        if (p->ptr_to[id] == to && p->ptr_sc[id] == sc) return id;
    uint32_t id = to ? add_type(p, OP_TYPE_POINTER, sc, to) : 0;
    if (id) p->ptr_sc[id] = sc, p->ptr_to[id] = to;
    return id;
}

// The changed pointer type for a pointer of type ty derived from a variable of kind k; 0 when it cannot be changed.
static uint32_t changed_ptr(Sp *p, uint32_t ty, int k) {
    if (!p->ptr_to[ty]) return 0;
    if (k == K_DEMOTE) return ptr_type(p, SC_PRIVATE, p->ptr_to[ty]);
    uint32_t it = int_of(p, p->ptr_to[ty], k == K_SINT);
    return it ? ptr_type(p, p->ptr_sc[ty], it) : 0;
}

static void scan_types(Sp *p, const uint32_t *w, size_t n) {
    for (size_t k = 5; k < n;) {
        uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
        const uint32_t *i = w + k;
        if (op == OP_TYPE_FLOAT && len >= 3 && i[2] == 32) p->f32[i[1]] = 1;
        else if (op == OP_TYPE_INT && len >= 4 && i[2] == 32) p->i32[i[1]] = i[3] ? 2 : 1;
        else if (op == OP_TYPE_VECTOR && len >= 4) p->vec_of[i[1]] = i[2], p->vec_n[i[1]] = i[3];
        else if (op == OP_TYPE_POINTER && len >= 4) p->ptr_sc[i[1]] = i[2], p->ptr_to[i[1]] = i[3];
        else if (op == OP_DECORATE && len >= 4 && i[2] == DEC_LOCATION) p->loc[i[1]] = (int32_t)i[3];
        k += len;
    }
}

// A use of a changed pointer this file does not rewrite: the variant is refused.
static int foreign_use(const Sp *p, const uint32_t *i, uint32_t op, uint32_t len) {
    uint32_t from = 0;
    if (op == OP_FUNCTION_CALL) from = 4;
    else if (op == OP_COPY_OBJECT || op == OP_PTR_ACCESS_CHAIN) from = 3;
    else if (op == OP_COPY_MEMORY) from = 1;
    else if (op == OP_SELECT) from = 4;
    else if (op == OP_PHI) from = 3;
    else return 0;
    for (uint32_t k = from; k < len; k++)
        if (i[k] < p->bound && p->kind[i[k]]) return 1;
    return 0;
}

// Plans the change: which variables change, and the new types of everything derived from them.
static int plan(Sp *p, const uint32_t *w, size_t n, const VkSpirvChange *c, size_t *first_fn, char *why, size_t cap) {
    int changed = 0;
    *first_fn = 0;
    for (size_t k = 5; k < n;) {
        uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
        const uint32_t *i = w + k;
        if (op == OP_FUNCTION && !*first_fn) *first_fn = k;
        if (op == OP_VARIABLE && !*first_fn && len >= 4 && p->loc[i[2]] >= 0 && p->loc[i[2]] < 32) {
            uint32_t bit = 1u << p->loc[i[2]];
            int kd = i[3] == SC_INPUT && (c->demote_in & bit) ? K_DEMOTE
                   : i[3] == SC_OUTPUT && (c->demote_out & bit) ? K_DEMOTE
                   : i[3] == SC_INPUT && (c->uint_in & bit) ? K_UINT
                   : i[3] == SC_INPUT && (c->sint_in & bit) ? K_SINT : K_NONE;
            if (kd && !(p->newty[i[2]] = changed_ptr(p, i[1], kd)))
                return snprintf(why, cap, "location %d: its type cannot be changed", p->loc[i[2]]), 0;
            if (kd && p->nvar == (int)(sizeof p->var / sizeof *p->var))
                return snprintf(why, cap, "more than %d variables to change", p->nvar), 0;
            if (kd) p->var[p->nvar++] = k;
            p->kind[i[2]] = (uint8_t)kd, changed |= kd != K_NONE;
        } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && len >= 4 && p->kind[i[3]]) {
            int kd = p->kind[i[3]];
            if (!(p->newty[i[2]] = changed_ptr(p, i[1], kd)))
                return snprintf(why, cap, "an access chain into a changed variable has a type that cannot change"), 0;
            p->kind[i[2]] = (uint8_t)kd;
        } else if (op == OP_LOAD && len >= 4 && p->kind[i[3]] >= K_UINT) {
            if (!(p->newty[i[2]] = int_of(p, i[1], p->kind[i[3]] == K_SINT)))
                return snprintf(why, cap, "a load of an integer input has a type that is not 32-bit float"), 0;
            p->newid[i[2]] = p->bound++;
        } else if (op == OP_STORE && len >= 3 && p->kind[i[1]] >= K_UINT) {
            return snprintf(why, cap, "a store to an input"), 0;
        } else if (foreign_use(p, i, op, len)) {
            return snprintf(why, cap, "opcode %u uses a changed variable", op), 0;
        }
        k += len;
    }
    if (!*first_fn) return snprintf(why, cap, "no function"), 0;
    (void)changed;   // nothing at the locations named: the same module (the caller's masks may name more)
    return 1;
}

// OpEntryPoint without the demoted variables (SPIR-V before 1.4 lists only Input and Output ones).
static int entry_point(const Sp *p, const uint32_t *i, uint32_t len, uint32_t **o, size_t *no, size_t *co) {
    uint32_t k = 3;
    while (k < len && !((i[k] & 0xff000000u) == 0 || (i[k] & 0xff0000u) == 0 || (i[k] & 0xff00u) == 0 ||
                        (i[k] & 0xffu) == 0))
        k++;
    k++;   // past the word that ends the name
    uint32_t buf[512], nb = 0;
    if (len > 512) return 0;
    for (uint32_t j = 0; j < len; j++)
        if (j < k || p->kind[i[j]] != K_DEMOTE) buf[nb++] = i[j];
    buf[0] = nb << 16 | OP_ENTRY_POINT;
    return push(o, no, co, buf, nb);
}

static int emit(Sp *p, const uint32_t *w, size_t n, size_t first_fn, uint32_t **o, size_t *no, size_t *co) {
    int ok = push(o, no, co, w, 5);
    (*o)[3] = p->bound;
    int keep_listed = w[1] >= 0x00010400;   // SPIR-V 1.4+: the interface lists every global variable used
    for (size_t k = 5; ok && k < n;) {
        uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
        const uint32_t *i = w + k;
        if (k == first_fn) {   // the new types, then the changed variables with theirs
            ok = push(o, no, co, p->types, p->ntypes);
            for (int v = 0; ok && v < p->nvar; v++) {   // as they were, with the new type and storage class
                const uint32_t *x = w + p->var[v];
                ok = push(o, no, co, x, x[0] >> 16);
                if (ok) (*o)[*no - (x[0] >> 16) + 1] = p->newty[x[2]];
                if (ok && p->kind[x[2]] == K_DEMOTE) (*o)[*no - (x[0] >> 16) + 3] = SC_PRIVATE;
            }
        }
        if (op == OP_ENTRY_POINT && !keep_listed) ok = ok && entry_point(p, i, len, o, no, co);
        else if ((op == OP_DECORATE || op == OP_DECORATE_ID || op == OP_DECORATE_STRING) && len >= 2 &&
                 p->kind[i[1]] == K_DEMOTE) {
        } else if (op == OP_VARIABLE && k < first_fn && len >= 3 && p->kind[i[2]]) {
        } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && len >= 4 && p->kind[i[2]]) {
            ok = ok && push(o, no, co, i, len);
            if (ok) (*o)[*no - len + 1] = p->newty[i[2]];
        } else if (op == OP_LOAD && len >= 4 && p->newid[i[2]]) {
            ok = ok && push(o, no, co, i, len);
            if (ok) (*o)[*no - len + 1] = p->newty[i[2]], (*o)[*no - len + 2] = p->newid[i[2]];
            uint32_t b[4] = {4u << 16 | OP_BITCAST, i[1], i[2], p->newid[i[2]]};
            ok = ok && push(o, no, co, b, 4);
        } else {
            ok = ok && push(o, no, co, i, len);
        }
        k += len;
    }
    return ok;
}

uint32_t *vk_spirv_change(const uint32_t *w, size_t n, const VkSpirvChange *c, size_t *out_n, char *why, size_t cap) {
    *out_n = 0;
    if (n < 5 || w[0] != 0x07230203) return snprintf(why, cap, "not a SPIR-V module"), NULL;
    for (size_t k = 5; k < n;) {
        uint32_t len = w[k] >> 16;
        if (!len || k + len > n) return snprintf(why, cap, "SPIR-V instruction %zu is cut", k), NULL;
        k += len;
    }
    Sp p = {w[3]};
    size_t ids = (size_t)w[3] + 64 + n;   // room for the new ids (at most one per instruction and a few types)
    p.loc = malloc(ids * sizeof *p.loc), p.kind = calloc(ids, 1), p.newty = calloc(ids, 4), p.newid = calloc(ids, 4);
    p.ptr_sc = calloc(ids, 4), p.ptr_to = calloc(ids, 4), p.vec_of = calloc(ids, 4), p.vec_n = calloc(ids, 4);
    p.f32 = calloc(ids, 4), p.i32 = calloc(ids, 4);
    uint32_t *o = NULL;
    size_t no = 0, co = 0, first_fn = 0;
    int ok = p.loc && p.kind && p.newty && p.newid && p.ptr_sc && p.ptr_to && p.vec_of && p.vec_n && p.f32 && p.i32;
    if (!ok) snprintf(why, cap, "out of memory");
    if (ok) {
        for (size_t i = 0; i < ids; i++) p.loc[i] = -1;
        scan_types(&p, w, n);
        ok = plan(&p, w, n, c, &first_fn, why, cap) && emit(&p, w, n, first_fn, &o, &no, &co);
        if (!ok && !why[0]) snprintf(why, cap, "out of memory");
    }
    free(p.loc), free(p.kind), free(p.newty), free(p.newid), free(p.ptr_sc), free(p.ptr_to), free(p.vec_of);
    free(p.vec_n), free(p.f32), free(p.i32), free(p.types);
    if (!ok) return free(o), NULL;
    *out_n = no;
    return o;
}
