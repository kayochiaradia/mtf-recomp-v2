// Trace the SSA values stored to BuiltIn Position in the translator's optimised vertex module.
#include <stdlib.h>
#include <string.h>
#include "vk_temporal.h"

enum {
    OP_EXT_INST_IMPORT = 11,
    OP_EXT_INST = 12,
    OP_ENTRY_POINT = 15,
    OP_TYPE_BOOL = 20,
    OP_TYPE_FLOAT = 22,
    OP_TYPE_VECTOR = 23,
    OP_TYPE_POINTER = 32,
    OP_CONSTANT_TRUE = 41,
    OP_CONSTANT_FALSE = 42,
    OP_CONSTANT = 43,
    OP_CONSTANT_COMPOSITE = 44,
    OP_CONSTANT_NULL = 46,
    OP_FUNCTION = 54,
    OP_FUNCTION_END = 56,
    OP_FUNCTION_CALL = 57,
    OP_VARIABLE = 59,
    OP_LOAD = 61,
    OP_STORE = 62,
    OP_COPY_MEMORY = 63,
    OP_COPY_MEMORY_SIZED = 64,
    OP_ACCESS_CHAIN = 65,
    OP_IN_BOUNDS_ACCESS_CHAIN = 66,
    OP_DECORATE = 71,
    OP_MEMBER_DECORATE = 72,
    OP_VECTOR_SHUFFLE = 79,
    OP_COMPOSITE_CONSTRUCT = 80,
    OP_COMPOSITE_EXTRACT = 81,
    OP_COMPOSITE_INSERT = 82,
    OP_COPY_OBJECT = 83,
    OP_CONVERT_F_TO_U = 109,
    OP_F_CONVERT = 115,
    OP_BITCAST = 124,
    OP_S_NEGATE = 126,
    OP_VECTOR_TIMES_SCALAR = 142,
    OP_DOT = 148,
    OP_LOGICAL_EQUAL = 164,
    OP_F_UNORD_GREATER_EQUAL = 191,
    OP_SHIFT_RIGHT_LOGICAL = 194,
    OP_NOT = 200,
    OP_BRANCH = 249,
    OP_KILL = 252,
};

// A value carries the interface sources of its operands. Undecoded definitions remain unknown.
// Each vector lane is independent, so an unrelated varying shuffled out of a vector adds no bank.
typedef struct {
    VkPositionInputs lane[4];
    uint32_t width, root, pointee, member, literal, binding, location;
    int constant, position, block, builtin, bound, located, glsl;
} Id;
static const VkPositionInputs immediate = {.known = 1};

static VkPositionInputs combine(VkPositionInputs a, VkPositionInputs b) {
    return (VkPositionInputs){a.banks | b.banks, a.attributes | b.attributes, a.known && b.known,
                              a.builtins | b.builtins};
}
static VkPositionInputs component(const Id *a, uint32_t k) {
    if (!a->width || (a->width != 1 && k >= a->width)) return (VkPositionInputs){0};
    return a->lane[a->width == 1 ? 0 : k];
}
static VkPositionInputs resource(const VkShader *s, Id v, uint32_t storage) {
    if (storage == 1 && v.located && v.location < 32)
        return (VkPositionInputs){.attributes = 1u << v.location, .known = 1};
    if (storage == 1 && v.builtin) {
        const int builtin[] = {42, 43, 4424, 4425, 4426};
        for (unsigned i = 0; i < 5; i++)
            if (v.builtin - 1 == builtin[i]) return (VkPositionInputs){0, 0, 1, 1u << i};
    }
    if (v.bound && (storage == 2 || storage == 12))
        for (int j = 0; j < s->nbind; j++) {
            const VkBinding *b = &s->bind[j];
            if (b->binding == v.binding && b->bank < 32 && (b->kind == VKB_BANK_WORDS || b->kind == VKB_UNIFORM_BANK))
                return (VkPositionInputs){.banks = 1u << b->bank, .known = 1};
        }
    return (VkPositionInputs){0};
}

static void annotation(Id *a, const uint32_t *i, unsigned op, unsigned len) {
    if (op == OP_MEMBER_DECORATE) {
        if (len == 5 && i[3] == 11 && i[4] == 0) a->block = 1, a->member = i[2];
    } else if (len == 4) {
        if (i[2] == 11) a->builtin = (int)i[3] + 1, a->position = i[3] == 0;
        if (i[2] == 30) a->located = 1, a->location = i[3];
        if (i[2] == 33) a->bound = 1, a->binding = i[3];
    }
}

static int operands(const uint32_t *i, unsigned start, unsigned len, uint32_t bound) {
    for (unsigned j = start; j < len; j++)
        if (!i[j] || i[j] >= bound) return 0;
    return 1;
}

static int expression(Id *ids, uint32_t bound, const uint32_t *i, unsigned n) {
    unsigned op = i[0] & 65535;
    Id *v = &ids[i[2]], *type = &ids[i[1]];
    if (op == OP_COMPOSITE_CONSTRUCT && operands(i, 3, n, bound)) { // CompositeConstruct
        for (unsigned j = 3; j < n; j++) {
            Id *a = &ids[i[j]];
            if (!a->width || v->width + a->width > 4) return 1;
            for (unsigned k = 0; k < a->width; k++)
                v->lane[v->width++] = a->lane[k];
        }
    } else if (op == OP_COMPOSITE_EXTRACT && n == 5 && i[3] < bound && i[4] < ids[i[3]].width) {
        v->width = 1, v->lane[0] = ids[i[3]].lane[i[4]];
    } else if (op == OP_COMPOSITE_INSERT && n == 6 && operands(i, 3, 5, bound)) { // CompositeInsert into a vector
        const Id *old = &ids[i[4]], *inserted = &ids[i[3]];
        if (old->width == type->width && i[5] < old->width && inserted->width == 1) {
            v->width = old->width;
            memcpy(v->lane, old->lane, sizeof v->lane);
            v->lane[i[5]] = inserted->lane[0];
        }
    } else if (op == OP_VECTOR_SHUFFLE && n <= 9 && n >= 6 && operands(i, 3, 5, bound)) {
        Id *a = &ids[i[3]], *b = &ids[i[4]];
        v->width = n - 5;
        for (unsigned k = 0; k < v->width; k++) {
            unsigned c = i[5 + k];
            if (c < a->width)
                v->lane[k] = a->lane[c];
            else if (c - a->width < b->width)
                v->lane[k] = b->lane[c - a->width];
        }
    } else if (op == OP_DOT && n == 5 && operands(i, 3, n, bound)) { // Dot
        if (!ids[i[3]].width || ids[i[3]].width != ids[i[4]].width) return 1;
        v->width = 1, v->lane[0] = immediate;
        for (unsigned j = 3; j < n; j++)
            for (unsigned k = 0; k < ids[i[j]].width; k++)
                v->lane[0] = combine(v->lane[0], ids[i[j]].lane[k]);
    } else {
        // Component-wise conversions, arithmetic, comparisons, shifts and GLSL's scalar math (including Fma).
        unsigned start = 3;
        if (op == OP_EXT_INST && n >= 6 && i[3] < bound && ids[i[3]].glsl &&
            ((i[4] >= 1 && i[4] <= 32) || (i[4] >= 37 && i[4] <= 50)))
            start = 5;
        else if (!(op == OP_COPY_OBJECT || (op >= OP_CONVERT_F_TO_U && op <= OP_F_CONVERT) || op == OP_BITCAST ||
                   (op >= OP_S_NEGATE && op <= OP_VECTOR_TIMES_SCALAR) ||
                   (op >= OP_LOGICAL_EQUAL && op <= OP_F_UNORD_GREATER_EQUAL) ||
                   (op >= OP_SHIFT_RIGHT_LOGICAL && op <= OP_NOT)))
            return 1;
        if (!operands(i, start, n, bound)) return 0;
        if (op == OP_BITCAST && (n != 4 || type->width != ids[i[3]].width)) return 1;
        v->width = type->width;
        for (unsigned k = 0; k < v->width; k++) {
            v->lane[k] = immediate;
            for (unsigned j = start; j < n; j++)
                v->lane[k] = combine(v->lane[k], component(&ids[i[j]], k));
        }
    }
    return 1;
}

// A single basic block gives a unique execution order. Calls, loops, aliasing stores and unresolved
// output pointers have no sound straight-line slice here. Leave their programs for inspection.
static int instruction(const VkShader *s, Id *ids, uint32_t bound, const uint32_t *i, unsigned n,
                       VkPositionInputs result[4], unsigned *written) {
    unsigned op = i[0] & 65535;
    if (op == OP_FUNCTION_CALL || (op >= OP_BRANCH && op <= OP_KILL) || op == OP_COPY_MEMORY ||
        op == OP_COPY_MEMORY_SIZED)
        return 0;
    if (op == OP_STORE) {
        if (n < 3 || !operands(i, 1, 3, bound)) return 0;
        Id *p = &ids[i[1]], *v = &ids[i[2]];
        if (!p->root || p->block) return 0;
        if (p->position) {
            if (p->position == 1 && v->width == 4) {
                memcpy(result, v->lane, sizeof v->lane);
                *written = 15;
            } else if (p->position >= 2 && p->position <= 5 && v->width == 1) {
                unsigned lane = (unsigned)p->position - 2;
                result[lane] = v->lane[0];
                *written |= 1u << lane;
            } else
                return 0;
        }
        return 1;
    }
    if (op == OP_DECORATE || op == OP_MEMBER_DECORATE) {
        if (n < 3 || i[1] >= bound) return 0;
        annotation(&ids[i[1]], i, op, n);
        return 1;
    }
    if (op == OP_EXT_INST_IMPORT && n >= 3 && i[1] < bound)
        ids[i[1]].glsl = n == 6 && !memcmp(i + 2, "GLSL.std.450", 13);
    if (op >= OP_TYPE_BOOL && op <= OP_TYPE_POINTER) {
        if (n < 2 || i[1] >= bound) return 0;
        Id *t = &ids[i[1]];
        if (op <= OP_TYPE_FLOAT) t->width = 1;
        if (op == OP_TYPE_VECTOR && n == 4 && i[3] <= 4) t->width = i[3];
        if (op == OP_TYPE_POINTER && n == 4 && i[3] < bound) t->pointee = i[3];
        return 1;
    }
    // Only instructions with a typed result below may name ids in words 1 and 2.
    if (n < 3 || i[1] >= bound || i[2] >= bound) return 1;
    Id *v = &ids[i[2]], *type = &ids[i[1]];
    if (op == OP_VARIABLE && n >= 4) {
        v->root = i[2];
        Id t = ids[type->pointee];
        v->block = i[3] == 3 && t.block, v->member = t.member;
        v->position &= i[3] == 3;
        v->lane[0] = resource(s, *v, i[3]);
    } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && n >= 5 && operands(i, 3, n, bound)) {
        *v = ids[i[3]];
        unsigned sub = 4;
        if (v->block) {
            if (!ids[i[sub]].constant) return 0;
            v->position = ids[i[sub++]].literal == v->member;
            v->block = 0;
        }
        if (v->position && sub < n) {
            if (v->position != 1 || sub + 1 != n || !ids[i[sub]].constant || ids[i[sub]].literal >= 4) return 0;
            v->position = 2 + (int)ids[i[sub]].literal;
        }
        for (unsigned j = 4; j < n; j++)
            v->lane[0] = combine(v->lane[0], ids[i[j]].lane[0]);
    } else if (op == OP_CONSTANT && n == 4) {
        v->constant = 1, v->literal = i[3], v->width = 1, v->lane[0] = immediate;
    } else if (op == OP_CONSTANT_TRUE || op == OP_CONSTANT_FALSE || op == OP_CONSTANT_COMPOSITE ||
               op == OP_CONSTANT_NULL) {
        v->width = type->width;
        for (unsigned k = 0; k < v->width; k++)
            v->lane[k] = immediate;
    } else if (op == OP_LOAD && n >= 4 && i[3] < bound) {
        v->width = type->width;
        Id *ptr = &ids[i[3]];
        for (unsigned k = 0; k < v->width; k++)
            v->lane[k] = ptr->position ? result[ptr->position == 1 ? k : (unsigned)ptr->position - 2] : ptr->lane[0];
    } else
        return expression(ids, bound, i, n);
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#temporal-census
VkPositionInputs vk_position_inputs(const VkShader *s) {
    const uint32_t *w = s->spv;
    VkPositionInputs result = {0};
    if (!w || s->nspv < 5 || w[0] != 0x07230203 || w[s->nspv - 1] != (1u << 16 | OP_FUNCTION_END) || !w[3] ||
        w[3] > 1000000)
        return result;
    Id *ids = calloc(w[3], sizeof *ids);
    if (!ids) return result;
    VkPositionInputs lanes[4] = {0};
    unsigned written = 0;
    int entries = 0, functions = 0, ok = 1;
    for (size_t k = 5; k < s->nspv && ok;) {
        unsigned n = w[k] >> 16, op = w[k] & 65535;
        if (!n || n > s->nspv - k) {
            ok = 0;
            break;
        }
        if (op == OP_ENTRY_POINT) ok = n >= 4 && w[k + 1] == 0 && !entries++;
        if (op == OP_FUNCTION) ok = !functions++;
        if (ok) ok = instruction(s, ids, w[3], w + k, n, lanes, &written);
        k += n;
    }
    free(ids);
    if (ok && written == 15 && entries == 1 && functions == 1) {
        result = immediate;
        for (unsigned k = 0; k < 4; k++)
            result = combine(result, lanes[k]);
    }
    return result;
}
