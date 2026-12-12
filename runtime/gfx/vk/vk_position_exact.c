// Trace the SSA values stored to BuiltIn Position in the translator's optimised vertex module.
#include <stdlib.h>
#include <string.h>
#include "vk_position_inputs.h"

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
    OP_FUNCTION_PARAMETER = 55,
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
    OP_PHI = 245,
    OP_LOOP_MERGE = 246,
    OP_LABEL = 248,
    OP_BRANCH = 249,
    OP_KILL = 252,
    OP_RETURN = 253,
    OP_RETURN_VALUE = 254,
    OP_UNREACHABLE = 255,
};

// A value carries the interface sources of its operands. Undecoded definitions remain unknown.
// Each vector lane is independent, so an unrelated varying shuffled out of a vector adds no bank.
typedef struct {
    VkPositionInputs lane[4];
    uint32_t width, root, pointee, member, literal, binding, location;
    size_t function_at;
    int constant, position, block, builtin, bound, located, glsl;
} Id;
static const VkPositionInputs immediate = {.reason = POS_OK};

static VkPositionInputs combine(VkPositionInputs a, VkPositionInputs b) {
    return (VkPositionInputs){a.banks | b.banks, a.attributes | b.attributes, a.reason != POS_OK ? a.reason : b.reason,
                              a.builtins | b.builtins};
}
static VkPositionInputs component(const Id *a, uint32_t k) {
    if (!a->width || (a->width != 1 && k >= a->width)) return (VkPositionInputs){0};
    return a->lane[a->width == 1 ? 0 : k];
}
static VkPositionInputs resource(const VkShader *s, Id v, uint32_t storage) {
    if (storage == 1 && v.located && v.location < 32)
        return (VkPositionInputs){.attributes = 1u << v.location, .reason = POS_OK};
    if (storage == 1 && v.builtin) {
        const int builtin[] = {42, 43, 4424, 4425, 4426};
        for (unsigned i = 0; i < 5; i++)
            if (v.builtin - 1 == builtin[i]) return (VkPositionInputs){0, 0, POS_OK, 1u << i};
    }
    if (v.bound && (storage == 2 || storage == 12))
        for (int j = 0; j < s->nbind; j++) {
            const VkBinding *b = &s->bind[j];
            if (b->binding == v.binding && b->bank < 32 && (b->kind == VKB_BANK_WORDS || b->kind == VKB_UNIFORM_BANK))
                return (VkPositionInputs){.banks = 1u << b->bank, .reason = POS_OK};
        }
    return (VkPositionInputs){.reason = storage == 6 || storage == 7 ? POS_MEMORY : POS_RESOURCE};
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

static int glsl_math(unsigned op) {
    return (op >= 1 && op <= 32) || (op >= 37 && op <= 50);
}

static int component_op(unsigned op) {
    return op == OP_COPY_OBJECT || (op >= OP_CONVERT_F_TO_U && op <= OP_F_CONVERT) || op == OP_BITCAST ||
           (op >= OP_S_NEGATE && op <= OP_VECTOR_TIMES_SCALAR) ||
           (op >= OP_LOGICAL_EQUAL && op <= OP_F_UNORD_GREATER_EQUAL) || (op >= OP_SHIFT_RIGHT_LOGICAL && op <= OP_NOT);
}

static int expression(Id *ids, uint32_t bound, const uint32_t *i, unsigned n) {
    unsigned op = i[0] & 65535;
    Id *v = &ids[i[2]], *type = &ids[i[1]];
    if (op == OP_COMPOSITE_CONSTRUCT && type->width && operands(i, 3, n, bound)) { // CompositeConstruct
        for (unsigned j = 3; j < n; j++) {
            Id *a = &ids[i[j]];
            if (!a->width || v->width + a->width > 4) {
                v->width = 0;
                return 1;
            }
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
        if (!a->width || !b->width) return 1;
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
        if (op == OP_EXT_INST && n >= 6 && i[3] < bound && ids[i[3]].glsl && glsl_math(i[4]))
            start = 5;
        else if (!component_op(op))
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

// Only the caller can establish an execution order across basic blocks and calls.
static VkPositionReason instruction(const VkShader *s, Id *ids, uint32_t bound, const uint32_t *i, unsigned n,
                                    VkPositionInputs result[4], unsigned *written) {
    unsigned op = i[0] & 65535;
    if (op == OP_LOOP_MERGE) return POS_LOOP;
    if (op == OP_PHI) return POS_PHI;
    if (op >= OP_BRANCH && op <= OP_KILL) return POS_BRANCH;
    if (op == OP_COPY_MEMORY || op == OP_COPY_MEMORY_SIZED) return POS_MEMORY;
    if (op == OP_STORE) {
        if (n < 3 || !operands(i, 1, 3, bound)) return POS_MODULE;
        Id *p = &ids[i[1]], *v = &ids[i[2]];
        if (!p->root || p->block) return POS_POINTER;
        if (p->position) {
            if (p->position == 1 && v->width == 4) {
                memcpy(result, v->lane, sizeof v->lane);
                *written = 15;
            } else if (p->position >= 2 && p->position <= 5 && v->width == 1) {
                unsigned lane = (unsigned)p->position - 2;
                result[lane] = v->lane[0];
                *written |= 1u << lane;
            } else
                return POS_UNSUPPORTED;
        }
        return POS_OK;
    }
    if (op == OP_DECORATE || op == OP_MEMBER_DECORATE) {
        if (n < 3 || i[1] >= bound) return POS_MODULE;
        annotation(&ids[i[1]], i, op, n);
        return POS_OK;
    }
    if (op == OP_EXT_INST_IMPORT && n >= 3 && i[1] < bound)
        ids[i[1]].glsl = n == 6 && !memcmp(i + 2, "GLSL.std.450", 13);
    if (op >= OP_TYPE_BOOL && op <= OP_TYPE_POINTER) {
        if (n < 2 || i[1] >= bound) return POS_MODULE;
        Id *t = &ids[i[1]];
        if (op <= OP_TYPE_FLOAT) t->width = 1;
        if (op == OP_TYPE_VECTOR && n == 4 && i[3] <= 4) t->width = i[3];
        if (op == OP_TYPE_POINTER && n == 4 && i[3] < bound) t->pointee = i[3];
        return POS_OK;
    }
    // Only instructions with a typed result below may name ids in words 1 and 2.
    if (n < 3 || i[1] >= bound || i[2] >= bound) return POS_OK;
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
            if (!ids[i[sub]].constant) return POS_INDEX;
            v->position = ids[i[sub++]].literal == v->member;
            v->block = 0;
        }
        if (v->position && sub < n) {
            if (!ids[i[sub]].constant) return POS_INDEX;
            if (v->position != 1 || sub + 1 != n || ids[i[sub]].literal >= 4) return POS_POINTER;
            v->position = 2 + (int)ids[i[sub]].literal;
        }
        for (unsigned j = 4; j < n; j++) {
            VkPositionInputs index = ids[i[j]].lane[0];
            if (index.reason != POS_OK) index.reason = POS_INDEX;
            v->lane[0] = combine(v->lane[0], index);
        }
    } else if (op == OP_COPY_OBJECT && n == 4 && i[3] < bound && type->pointee) {
        *v = ids[i[3]]; // an exact pointer alias keeps its root and all index dependencies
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
        if (!ptr->root) {
            for (unsigned k = 0; k < v->width; k++) v->lane[k].reason = POS_POINTER;
            return POS_OK;
        }
        for (unsigned k = 0; k < v->width; k++)
            v->lane[k] = ptr->position ? result[ptr->position == 1 ? k : (unsigned)ptr->position - 2] : ptr->lane[0];
    } else
        return expression(ids, bound, i, n) ? POS_OK : POS_MODULE;
    return POS_OK;
}

// Follow a single-block leaf called with scalar/vector values. Only read-only instructions are admitted:
// there is no need to model a callee stack or to invalidate caller memory after the call.
static VkPositionReason leaf(const VkShader *s, Id *ids, uint32_t bound, const uint32_t *call, unsigned argc,
                             VkPositionInputs lanes[4]) {
    if (argc < 4 || !operands(call, 1, argc, bound)) return POS_MODULE;
    size_t at = ids[call[3]].function_at;
    if (!at) return POS_CALL;
    const uint32_t *w = s->spv;
    at += w[at] >> 16;
    unsigned arg = 4;
    int labelled = 0;
    unsigned written = 0;
    for (; at < s->nspv; at += w[at] >> 16) {
        const uint32_t *i = w + at;
        unsigned n = i[0] >> 16, op = i[0] & 65535;
        if (op == OP_FUNCTION_PARAMETER && !labelled) {
            if (arg >= argc || n != 3 || !operands(i, 1, 3, bound)) return POS_CALL;
            Id *value = &ids[call[arg++]];
            if (!value->width || value->root || ids[i[1]].width != value->width) return POS_CALL;
            ids[i[2]] = *value;
        } else if (op == OP_LABEL && !labelled && arg == argc) {
            labelled = 1;
        } else if (op == OP_RETURN_VALUE && labelled && n == 2 && i[1] < bound) {
            Id value = ids[i[1]];
            if (!value.width || value.root || value.width != ids[call[1]].width) return POS_CALL;
            ids[call[2]] = value;
            return POS_OK;
        } else {
            // Other opcodes can store through an alias, terminate the invocation or call another function.
            int read = op == OP_LOAD || op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN;
            int math = op == OP_EXT_INST || (op >= OP_VECTOR_SHUFFLE && op <= OP_COMPOSITE_INSERT) ||
                       op == OP_DOT || component_op(op);
            if (!labelled || !(read || math) || n < 3 || !operands(i, 1, 3, bound)) return POS_CALL;
            if (op == OP_EXT_INST && (n < 6 || i[3] >= bound || !ids[i[3]].glsl || !glsl_math(i[4]))) return POS_CALL;
            ids[i[2]] = (Id){0}; // the same helper may be called with different inputs later in the shader
            VkPositionReason reason = instruction(s, ids, bound, i, n, lanes, &written);
            if (reason != POS_OK) return reason;
        }
    }
    return POS_CALL;
}

// Index function definitions before analysing the entry. SPIR-V may define the callee after its caller.
static VkPositionReason definitions(const VkShader *s, Id *ids, uint32_t bound, uint32_t *entry) {
    const uint32_t *w = s->spv;
    for (size_t k = 5; k < s->nspv;) {
        const uint32_t *i = w + k;
        unsigned n = i[0] >> 16, op = i[0] & 65535;
        if (!n || n > s->nspv - k) return POS_MODULE;
        if (op == OP_ENTRY_POINT) {
            if (*entry || n < 4 || i[1] != 0 || !i[2] || i[2] >= bound) return POS_ENTRY;
            *entry = i[2];
        }
        if (op == OP_FUNCTION) {
            if (n != 5 || !i[2] || i[2] >= bound) return POS_MODULE;
            ids[i[2]].function_at = k;
        }
        k += n;
    }
    return *entry && ids[*entry].function_at ? POS_OK : POS_ENTRY;
}

// doc: docs/dev/reference/vk-backend.md#temporal-census
VkPositionInputs vk_position_exact(const VkShader *s) {
    const uint32_t *w = s->spv;
    if (!w) return (VkPositionInputs){.reason = POS_NO_MODULE};
    if (s->nspv < 5 || w[0] != 0x07230203 || w[s->nspv - 1] != (1u << 16 | OP_FUNCTION_END) || !w[3] ||
        w[3] > 1000000)
        return (VkPositionInputs){.reason = POS_MODULE};
    Id *ids = calloc(w[3], sizeof *ids);
    if (!ids) return (VkPositionInputs){.reason = POS_ALLOCATION};
    uint32_t entry = 0;
    VkPositionReason reason = definitions(s, ids, w[3], &entry);
    VkPositionInputs lanes[4];
    for (unsigned k = 0; k < 4; k++) lanes[k] = (VkPositionInputs){.reason = POS_INCOMPLETE};
    unsigned written = 0;
    uint32_t label = 0, predecessor = 0;
    int active = 1; // declarations, then the entry function only
    for (size_t k = 5; k < s->nspv && reason == POS_OK; k += w[k] >> 16) {
        const uint32_t *i = w + k;
        unsigned n = i[0] >> 16, op = i[0] & 65535;
        if (op == OP_FUNCTION) active = i[2] == entry;
        if (!active) continue;
        if (op == OP_LABEL) {
            if (n != 2 || !operands(i, 1, 2, w[3])) {
                reason = POS_MODULE;
                break;
            }
            predecessor = label;
            label = i[1];
        }
        if (op == OP_PHI && n == 5 && operands(i, 1, n, w[3]) && i[4] == predecessor) {
            ids[i[2]] = ids[i[3]]; // exactly one incoming edge and the predecessor was analysed
            continue;
        }
        if (op == OP_RETURN) break;
        if (op == OP_UNREACHABLE || op == OP_RETURN_VALUE || op == OP_FUNCTION_END) {
            reason = POS_MODULE;
            break;
        }
        if (op == OP_FUNCTION_CALL)
            reason = leaf(s, ids, w[3], i, n, lanes);
        else if (op == OP_BRANCH && n == 2 && k + n + 1 < s->nspv &&
                 w[k + n] == (2u << 16 | OP_LABEL) && w[k + n + 1] == i[1])
            continue; // one path into the immediately following block
        else
            reason = instruction(s, ids, w[3], i, n, lanes, &written);
    }
    free(ids);
    if (reason != POS_OK) return (VkPositionInputs){.reason = reason};
    if (written != 15) return (VkPositionInputs){.reason = POS_INCOMPLETE};
    VkPositionInputs result = immediate;
    for (unsigned k = 0; k < 4; k++) result = combine(result, lanes[k]);
    return result;
}
