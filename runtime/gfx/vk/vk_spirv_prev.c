// Re-evaluate the vertex call tree with previous constant banks and an isolated Position output.
#include <stdlib.h>
#include <string.h>
#include "vk_position_module.h"
#include "vk_spirv_prev.h"

enum { DecLocation = 30, DecBinding = 33, DecSet = 34, IdLimit = 1000000 };
typedef struct {
    PositionModule m;
    uint32_t *map, bound, wrapper, position, output, out_type, vec4, location;
    const VkPreviousBinding **bank;
    uint8_t *live;
    uint32_t *work, nwork, possible;
    uint32_t block, false_id, bool_type, bank_views, set_literals;
    uint8_t *empty_choice;
    uint32_t *words;
    size_t used, capacity;
    const char *reason;
} Rewrite;

static uint32_t fresh(Rewrite *r) {
    if (r->bound >= IdLimit) {
        r->reason = "id bound overflow";
        return 0;
    }
    return r->bound++;
}

static uint32_t *append(Rewrite *r, const uint32_t *words, size_t count) {
    if (r->reason) return NULL;
    size_t limit = SIZE_MAX / sizeof *words;
    if (count > limit - r->used) {
        r->reason = "module size overflow";
        return NULL;
    }
    size_t end = r->used + count;
    if (end > r->capacity) {
        size_t cap = r->capacity > limit / 2 ? limit : r->capacity * 2;
        if (cap < end) cap = end;
        uint32_t *p = realloc(r->words, cap * sizeof *p);
        if (!p) {
            r->reason = "allocation";
            return NULL;
        }
        r->words = p;
        r->capacity = cap;
    }
    uint32_t *p = r->words + r->used;
    memcpy(p, words, count * sizeof *words);
    r->used = end;
    return p;
}
#define EMIT(r, ...) append(r, (const uint32_t[]){__VA_ARGS__}, sizeof((const uint32_t[]){__VA_ARGS__}) / 4)
#define HEAD(n, op) ((uint32_t)(n) << 16 | (op))

static uint32_t mapped(const Rewrite *r, uint32_t id) { return r->map[id] ? r->map[id] : id; }

static const char *output_interface(Rewrite *r, uint32_t id) {
    PositionId *v = &r->m.id[id];
    uint32_t type = r->m.id[v->type].def[3];
    const uint32_t *t = r->m.id[type].def;
    if (!t || sp_len(v->def) != 4) return "unsupported output interface";
    if (v->location != UINT32_MAX) {
        // Wider or aggregate varyings may cover more than their base Location.
        const uint32_t *scalar = sp_op(t) == SpVector ? r->m.id[t[2]].def : t;
        if (!scalar || (sp_op(scalar) != SpFloat && sp_op(scalar) != SpInt) || scalar[2] > 32)
            return "unsupported output interface";
        if (v->location == r->location) return "output location collision";
    }
    uint32_t member = r->m.id[type].position_member;
    if (v->builtin && member == UINT32_MAX) return NULL;
    if (r->position) return "ambiguous Position";
    if (member != UINT32_MAX) {
        if (sp_op(t) != SpStruct || member >= sp_len(t) - 2) return "unsupported Position";
        type = t[2 + member];
        t = r->m.id[type].def;
    }
    if (!t || sp_op(t) != SpVector || t[3] != 4) return "unsupported Position";
    const uint32_t *scalar = r->m.id[t[2]].def;
    if (!scalar || sp_op(scalar) != SpFloat || scalar[2] != 32) return "unsupported Position";
    r->position = id;
    r->vec4 = type;
    return NULL;
}

static const char *plan_banks(Rewrite *r, uint32_t needed, const VkPreviousBinding *table, size_t count) {
    uint32_t seen = 0;
    const VkShader *vs = r->m.shader;
    for (size_t k = 0; k < count; k++) {
        const VkPreviousBinding *b = table + k;
        if (b->bank >= 32 || b->source_binding > UINT16_MAX || b->set == UINT32_MAX || b->binding > UINT16_MAX)
            return "binding overflow";
        uint32_t bit = 1u << b->bank;
        if (!(needed & bit)) return "unexpected bank";
        for (size_t j = 0; j < k; j++)
            if ((table[j].set == b->set && table[j].binding == b->binding) ||
                table[j].source_binding == b->source_binding)
                return "descriptor collision";
        int known = 0;
        for (int t = 0; t < vs->nbind; t++) {
            const VkBinding *src = &vs->bind[t];
            if (src->binding == b->source_binding && src->bank == b->bank &&
                (src->kind == VKB_UNIFORM_BANK || src->kind == VKB_BANK_WORDS))
                known++;
        }
        if (known != 1) return "missing source descriptor";
        for (uint32_t j = 1; j < r->m.bound; j++) {
            PositionId *v = &r->m.id[j];
            if (v->root != j || v->binding == UINT32_MAX) continue;
            if (v->set == b->set && v->binding == b->binding) return "descriptor collision";
            if (v->set || v->binding != b->source_binding) continue;
            if (sp_storage(&r->m, j) != ScUniform && sp_storage(&r->m, j) != ScStorage)
                return "unsupported bank descriptor";
            r->bank[j] = b;
            r->bank_views++;
            r->map[j] = fresh(r);
            seen |= bit;
        }
    }
    for (uint32_t j = 1; j < r->m.bound; j++) {
        const PositionId *v = &r->m.id[j];
        if (v->root != j || v->set || v->binding == UINT32_MAX || r->bank[j]) continue;
        for (int t = 0; t < vs->nbind; t++) {
            const VkBinding *src = &vs->bind[t];
            if (src->binding == v->binding && src->bank < 32 && (needed & (1u << src->bank)) &&
                (src->kind == VKB_UNIFORM_BANK || src->kind == VKB_BANK_WORDS))
                return "missing previous binding";
        }
    }
    return seen == needed ? NULL : "missing previous binding";
}

static const char *plan(Rewrite *r) {
    PositionModule *m = &r->m;
    uint32_t *queue = malloc(m->bound * sizeof *queue);
    if (!queue) return "allocation";
    unsigned functions = 1;
    queue[0] = m->entry;
    m->id[m->entry].reachable = 1;
    for (unsigned k = 0; k < functions; k++) {
        for (const uint32_t *i = m->id[queue[k]].def; sp_op(i) != SpEnd; i += sp_len(i)) {
            if (sp_op(i) != SpCall) continue;
            if (sp_len(i) < 4 || !sp_id(m, i[3]) || !m->id[i[3]].def || sp_op(m->id[i[3]].def) != SpFunction) {
                free(queue);
                return "unsupported call";
            }
            if (!m->id[i[3]].reachable) {
                queue[functions++] = i[3];
                m->id[i[3]].reachable = 1;
            }
        }
    }
    free(queue);
    for (uint32_t j = 1; j < m->bound; j++) {
        PositionId *v = &m->id[j];
        if (m->id[v->owner].reachable || (v->root == j && sp_storage(m, j) == ScPrivate))
            r->map[j] = fresh(r);
        else if (v->root == j && sp_storage(m, j) == ScOutput) {
            const char *reason = output_interface(r, j);
            if (reason) return reason;
        }
    }
    if (!r->position) return "unsupported Position";
    for (uint32_t j = 1; j < m->bound; j++) {
        const uint32_t *t = m->id[j].def;
        if (t && sp_op(t) == SpPointer && t[2] == ScOutput && t[3] == r->vec4) r->out_type = j;
    }
    r->output = fresh(r);
    r->wrapper = fresh(r);
    if (!m->id[r->position].builtin) r->map[r->position] = r->output;
    return r->reason;
}

static void annotations(Rewrite *r) {
    const PositionModule *m = &r->m;
    const uint32_t *w = m->shader->spv;
    EMIT(r, HEAD(4, SpDecorate), r->output, DecLocation, r->location);
    uint32_t block = m->id[m->id[r->position].type].def[3];
    int invariant = 0, relaxed = 0;
    for (size_t k = 5; k < m->declarations && !r->reason; k += sp_len(w + k)) {
        const uint32_t *i = w + k;
        unsigned op = sp_op(i), n = sp_len(i);
        if ((op == SpDecorate && i[2] == 21) || (op == SpMember && i[3] == 21)) {
            r->reason = "volatile memory";
        } else if (op == SpMember && i[3] == DecLocation) {
            r->reason = "unsupported output interface";
        } else if ((op == SpMember && i[1] == block && i[2] == m->id[block].position_member) ||
                   (op == SpDecorate && i[1] == r->position)) {
            unsigned dec = i[op == SpMember ? 3 : 2];
            invariant |= dec == 18;
            relaxed |= dec == 0;
        } else if (op == SpDecorate && r->map[i[1]]) {
            unsigned dec = i[2];
            uint32_t *p = append(r, i, n);
            if (!p) return;
            p[1] = r->map[i[1]];
            if (r->bank[i[1]] && dec == DecSet) {
                p[3] = r->bank[i[1]]->set;
                r->set_literals++;
            }
            if (r->bank[i[1]] && dec == DecBinding) p[3] = r->bank[i[1]]->binding;
        }
    }
    // Vulkan requires both decorations; a module without one is not valid input.
    if (!r->reason && r->set_literals != r->bank_views) r->reason = "missing descriptor set decoration";
    if (invariant) EMIT(r, HEAD(3, SpDecorate), r->output, 18u);
    if (relaxed) EMIT(r, HEAD(3, SpDecorate), r->output, 0u);
}

static void entry(Rewrite *r, const uint32_t *i) {
    unsigned n = sp_len(i);
    uint32_t *p = append(r, i, n);
    if (!p) return;
    size_t at = r->used - n;
    p[2] = r->wrapper;
    append(r, &r->output, 1);
    if (r->m.shader->spv[1] >= 0x10400) {
        const char *name = (const char *)(i + 3);
        const char *end = memchr(name, 0, (n - 3) * 4);
        if (!end) {
            r->reason = "invalid entry interface";
            return;
        }
        for (unsigned j = 4 + (unsigned)(end - name) / 4; j < n; j++) {
            uint32_t id = i[j];
            if (!sp_id(&r->m, id)) {
                r->reason = "invalid entry interface";
                return;
            }
            if (id != r->position && r->map[id]) append(r, &r->map[id], 1);
        }
    }
    if (r->used - at > UINT16_MAX) r->reason = "entry interface overflow";
    if (!r->reason) r->words[at] = HEAD(r->used - at, SpEntry);
}

static void globals(Rewrite *r) {
    if (r->false_id) EMIT(r, HEAD(3, SpFalse), r->bool_type, r->false_id);
    if (!r->out_type) {
        r->out_type = fresh(r);
        EMIT(r, HEAD(4, SpPointer), r->out_type, ScOutput, r->vec4);
    }
    EMIT(r, HEAD(4, SpVariable), r->out_type, r->output, ScOutput);
    for (uint32_t j = 1; j < r->m.bound; j++) {
        const PositionId *v = &r->m.id[j];
        if (!r->map[j] || v->owner || j == r->position) continue;
        if (sp_len(v->def) == 5 && r->m.id[v->def[4]].def && sp_op(r->m.id[v->def[4]].def) == SpVariable) {
            r->reason = "variable pointer initializer";
            return;
        }
        uint32_t *p = append(r, v->def, sp_len(v->def));
        if (p) p[2] = r->map[j];
    }
}

// The same operand grammar drives both liveness (no destination) and ID substitution.
static void operands(Rewrite *r, const uint32_t *i, uint32_t *p, unsigned first, unsigned end) {
    for (unsigned j = first; j < end; j++) {
        uint32_t id = i[j];
        if (!sp_id(&r->m, id)) {
            r->reason = "invalid id operand";
            return;
        }
        if (p)
            p[j] = mapped(r, id);
        else if (r->m.id[id].owner && !r->live[id] && r->m.id[id].def != i) {
            r->live[id] = 1;
            r->work[r->nwork++] = id;
        }
    }
}

// Only direct output roots, chains and pointer copies can identify which block member is written.
// A whole Position-block load/store or an escaping output pointer has no safe varying counterpart.
static int output_access(Rewrite *r, const uint32_t *i) {
    unsigned op = sp_op(i);
    if (op == SpStore || op == SpLoad) {
        if (sp_len(i) != (op == SpStore ? 3u : 4u)) {
            r->reason = "memory access operands";
            return 1;
        }
        uint32_t ptr = i[op == SpStore ? 1 : 3];
        if (!sp_id(&r->m, ptr)) {
            r->reason = "invalid id operand";
            return 1;
        }
        unsigned storage = sp_storage(&r->m, ptr);
        const PositionId *v = &r->m.id[ptr];
        if (storage == ScOutput) {
            if (!v->root || v->member_pending)
                r->reason = "unsupported Position pointer";
            else if (!v->lanes) {
                if (op == SpLoad) r->reason = "read of another output";
                return 1; // Drop only the cloned write.
            }
        } else if (op == SpStore && storage != ScPrivate && storage != ScFunction)
            r->reason = "external side effect";
    }
    if ((op == SpChain || op == SpInBounds) && sp_len(i) >= 4 && i[3] == r->position && !r->map[r->position]) {
        if (sp_len(i) < 5)
            r->reason = "unsupported Position pointer";
        else if (r->m.id[i[2]].lanes) {
            unsigned n = sp_len(i) - 1;
            uint32_t *p = append(r, i + 1, n);
            if (p) {
                p[0] = HEAD(n, n == 4 ? SpCopy : op);
                p[1] = i[1];
                p[2] = mapped(r, i[2]);
                p[3] = r->output;
                operands(r, i + 1, p, 4, n);
            }
            return 1;
        }
    }
    if (op == SpCopy && sp_len(i) >= 4 && sp_id(&r->m, i[3]) && r->m.id[i[3]].member_pending)
        r->reason = "unsupported Position pointer";
    return 0;
}

// One switch over the operand grammar, kept whole (about 90 lines) on purpose: liveness (p == NULL) and the copy use the
// same table, so what is judged live is exactly what is renumbered.
static void clone_operands(Rewrite *r, const uint32_t *i, uint32_t *p) {
    unsigned op = sp_op(i), n = sp_len(i);
    if (op == 8 || op == 317) return; // debug line
    unsigned first = 1, end = n;
    switch (op) {
    case 0:
    case SpEnd:
    case SpReturn:
    case SpUnreachable:
        return;
    case SpFunction:
        if (p) p[2] = mapped(r, i[2]);
        return; // function control is a literal
    case SpVariable:
        if (p) p[2] = mapped(r, i[2]);
        first = 4;
        break;
    case SpExt: {
        const uint32_t *set = n >= 5 && sp_id(&r->m, i[3]) ? r->m.id[i[3]].def : NULL;
        if (!set || sp_op(set) != SpImport || sp_len(set) != 6 || memcmp(set + 2, "GLSL.std.450", 13) || !i[4] ||
            i[4] > 81 || i[4] == 35 || i[4] == 51)
            r->reason = "unsupported extended instruction";
        if (p) p[2] = mapped(r, i[2]);
        first = 5;
        break;
    }
    case SpLoop:
        if (n != 4) r->reason = "unsupported loop control";
        end = 3;
        break;
    case SpSelection:
        end = 2;
        break;
    case SpConditional:
        end = 4;
        if (r->empty_choice[r->block]) {
            if (p) p[1] = r->false_id;
            first = 2;
        }
        break;
    case SpSwitch: {
        const uint32_t *ty = n >= 3 && sp_id(&r->m, i[1]) ? r->m.id[r->m.id[i[1]].type].def : NULL;
        if (!ty || sp_op(ty) != SpInt || ty[2] > 64) {
            r->reason = "unsupported switch";
            return;
        }
        for (unsigned j = 2, step = ty[2] > 32 ? 3 : 2; j < n; j += step) operands(r, i, p, j, j + 1);
        end = 2;
        break;
    }
    case SpExtract:
    case SpLength:
        end = 4;
        break;
    case SpShuffle:
    case SpInsert:
        end = 5;
        break;
    case SpCall:
        for (unsigned j = 4; j < n; j++)
            if (sp_storage(&r->m, i[j]) == ScOutput) r->reason = "unsupported Position pointer";
        break;
    case SpStore:
    case SpLoad:
    case SpChain:
    case SpInBounds:
    case SpCopy:
    case SpPhi:
    case SpLabel:
    case SpBranch:
    case SpReturnValue:
    case SpConstruct:
    case SpParameter:
        break;
    default:
        if (op >= 87 && op <= 98) {
            unsigned mask = op == 89 || op == 90 || op == 93 || op == 94 || op == 96 || op == 97 ? 6 : 5;
            if (n > mask) {
                if (i[mask] & ~255u) r->reason = "unsupported image access";
                operands(r, i, p, mask + 1, n);
                end = mask;
            }
        } else if (!(op == 77 || op == 78 || op == 84 || op == 86 || (op >= 100 && op <= 107) ||
                     (op >= 109 && op <= 116) || op == 124 || (op >= 126 && op <= 152) || (op >= 154 && op <= 191) ||
                     (op >= 194 && op <= 205))) {
            r->reason = "unsupported cloned instruction";
        }
    }
    if (n >= 3 && sp_id(&r->m, i[2]) && r->m.id[i[2]].def == i && sp_storage(&r->m, i[2]) == ScOutput && op != SpCopy &&
        op != SpChain && op != SpInBounds)
        r->reason = "unsupported Position pointer";
    if (!r->reason) operands(r, i, p, first, end);
}

static int disposable(unsigned op) {
    return op == SpPhi || op == SpLoad || op == SpLength || op == SpChain || op == SpInBounds || op == SpExt ||
           (op >= 77 && op <= 98) || (op >= 100 && op <= 107) || (op >= 109 && op <= 116) || op == 124 ||
           (op >= 126 && op <= 152) || (op >= 154 && op <= 191) || (op >= 194 && op <= 205);
}

// Remove SSA expressions feeding only discarded varying stores. Never guess a different branch or loop count.
static void mark_values(Rewrite *r) {
    const VkShader *vs = r->m.shader;
    int reachable = 0;
    for (size_t k = r->m.declarations; k < vs->nspv && !r->reason;) {
        const uint32_t *i = vs->spv + k;
        unsigned op = sp_op(i);
        k += sp_len(i);
        if (op == SpFunction) reachable = r->m.id[i[2]].reachable;
        if (!reachable) continue;
        if (op == SpLabel) r->block = i[1];
        if (op == SpStore && sp_storage(&r->m, i[1]) == ScOutput && r->m.id[i[1]].root && !r->m.id[i[1]].lanes)
            continue;
        if (disposable(op)) {
            if (op == SpLoad && sp_len(i) != 4) r->reason = "memory access operands";
        } else
            clone_operands(r, i, NULL);
    }
    for (uint32_t j = 0; j < r->nwork && !r->reason; j++) clone_operands(r, r->m.id[r->work[j]].def, NULL);
}

// A forward if whose arms only write discarded varyings can take either edge. Keep the structured CFG intact.
// A live phi at the merge still observes which edge was taken, even when both arms are empty.
static int empty_arm(const Rewrite *r, const uint32_t *label, const uint32_t *merge) {
    if (label == merge) return 1;
    if (label > merge) return 0;
    for (const uint32_t *i = label + 2; i < merge; i += sp_len(i)) {
        unsigned op = sp_op(i);
        if (op == SpBranch) return r->m.id[i[1]].def == merge;
        if (op == SpStore && sp_len(i) == 3 && sp_storage(&r->m, i[1]) == ScOutput && r->m.id[i[1]].root &&
            !r->m.id[i[1]].lanes)
            continue;
        if (op == 8 || op == 317 || (disposable(op) && !r->live[i[2]])) continue;
        return 0;
    }
    return 0;
}

static void live_values(Rewrite *r) {
    mark_values(r);
    const VkShader *vs = r->m.shader;
    for (size_t k = r->m.declarations; k < vs->nspv && !r->reason;) {
        const uint32_t *i = vs->spv + k;
        k += sp_len(i);
        if (sp_op(i) == SpLabel) r->block = i[1];
        if (sp_op(i) != SpSelection || !r->m.id[r->m.id[r->block].owner].reachable) continue;
        const uint32_t *branch = vs->spv + k, *merge = r->m.id[i[1]].def;
        if (sp_op(branch) != SpConditional || merge <= branch) continue;
        const uint32_t *a = r->m.id[branch[2]].def, *b = r->m.id[branch[3]].def;
        if (a <= branch || b <= branch || !empty_arm(r, a, merge) || !empty_arm(r, b, merge)) continue;
        int observed = 0;
        for (const uint32_t *p = merge + 2; sp_op(p) == SpPhi || sp_op(p) == 8 || sp_op(p) == 317; p += sp_len(p))
            if (sp_op(p) == SpPhi && r->live[p[2]]) observed = 1;
        if (!observed) {
            r->bool_type = r->m.id[branch[1]].type;
            if (!r->false_id) r->false_id = fresh(r);
            r->empty_choice[r->block] = 1;
        }
    }
    if (r->false_id) {
        memset(r->live, 0, r->m.bound);
        r->nwork = 0;
        mark_values(r);
    }
    for (uint32_t j = 1; j < r->m.bound; j++) {
        const PositionId *v = &r->m.id[j];
        if (v->owner && !r->live[j] && disposable(sp_op(v->def))) r->map[j] = 0;
    }
}

static void clone_instruction(Rewrite *r, const uint32_t *i) {
    unsigned op = sp_op(i);
    if (op == 8 || op == 317) return;
    if (op == SpLabel) r->block = i[1];
    if (disposable(op) && !r->live[i[2]]) return;
    if (output_access(r, i) || r->reason) return;
    if (op == SpLoad || op == SpLength) {
        if (sp_len(i) < 4 || !sp_id(&r->m, i[3])) {
            r->reason = "invalid id operand";
            return;
        }
        const PositionId *ptr = &r->m.id[i[3]];
        unsigned storage = sp_storage(&r->m, i[3]);
        if (!ptr->root && (storage == ScUniform || storage == ScStorage)) {
            r->reason = "unresolved descriptor pointer";
            return;
        }
        const PositionId *v = &r->m.id[ptr->root];
        for (int t = 0; t < r->m.shader->nbind; t++) {
            const VkBinding *b = &r->m.shader->bind[t];
            if ((b->kind == VKB_UNIFORM_BANK || b->kind == VKB_BANK_WORDS) && !v->set && b->binding == v->binding &&
                b->bank < 32 && !(r->possible & (1u << b->bank))) {
                r->reason = "unrelated bank needed by cloned control or memory";
                return;
            }
        }
    }
    uint32_t *p = append(r, i, sp_len(i));
    if (p) clone_operands(r, i, p);
}

static void emit_module(Rewrite *r) {
    const VkShader *vs = r->m.shader;
    const uint32_t *w = vs->spv;
    append(r, w, 5);
    int annotated = 0;
    for (size_t k = 5; k < vs->nspv && !r->reason; k += sp_len(w + k)) {
        const uint32_t *i = w + k;
        unsigned op = sp_op(i);
        if (!annotated && op >= SpVoid && op <= SpFunctionType) {
            annotations(r);
            annotated = 1;
        }
        if (k == r->m.declarations) globals(r);
        if (op == SpEntry)
            entry(r, i);
        else if (op == 16 && sp_len(i) == 3 && i[2] == 11)
            EMIT(r, HEAD(3, 16), r->wrapper, 11u); // Xfb
        else if (op == 16 || op == 331 || op == 10 || op == 5632 || op == 5633)
            r->reason = "unsupported module semantics";
        else
            append(r, i, sp_len(i));
    }
    int reachable = 0;
    for (size_t k = r->m.declarations; k < vs->nspv && !r->reason; k += sp_len(w + k)) {
        const uint32_t *i = w + k;
        if (sp_op(i) == SpFunction) reachable = r->m.id[i[2]].reachable;
        if (reachable) clone_instruction(r, i);
    }
    const uint32_t *fn = r->m.id[r->m.entry].def;
    uint32_t label = fresh(r), current = fresh(r), previous = fresh(r);
    EMIT(r, HEAD(5, SpFunction), fn[1], r->wrapper, 0u, fn[4], HEAD(2, SpLabel), label, HEAD(4, SpCall), fn[1], current,
         r->m.entry, HEAD(4, SpCall), fn[1], previous, mapped(r, r->m.entry), HEAD(1, SpReturn), HEAD(1, SpEnd));
    if (!r->reason) r->words[3] = r->bound;
}

// doc: docs/dev/reference/vk-backend.md#previous-position-vertex-variant
VkPreviousModule vk_spirv_previous(const VkShader *vs, const VkPositionFacts *facts, uint32_t shared,
                                   const VkPreviousBinding *bindings, size_t count, uint32_t location) {
    Rewrite r = {.location = location};
    if (!facts || facts->may.reason != POS_OK) return (VkPreviousModule){.reason = "unknown position inputs"};
    if (!vs || (count && !bindings) || count > VK_STAGE_BINDINGS || (shared & ~facts->may.banks) ||
        (vs->nbind && !vs->bind) || vs->nbind < 0 || vs->nbind > VK_STAGE_BINDINGS || location == UINT32_MAX)
        return (VkPreviousModule){.reason = "invalid request"};
    if (vs->spv && vs->nspv >= 5 && vs->spv[3] >= IdLimit) return (VkPreviousModule){.reason = "id bound overflow"};
    VkPositionReason parsed = vk_position_module(&r.m, vs);
    if (parsed != POS_OK) r.reason = vk_position_reason(parsed);
    if (!r.reason) {
        r.bound = r.m.bound;
        r.map = calloc(r.bound, sizeof *r.map);
        r.bank = calloc(r.bound, sizeof *r.bank);
        r.live = calloc(r.bound, sizeof *r.live);
        r.work = malloc(r.bound * sizeof *r.work);
        r.empty_choice = calloc(r.bound, sizeof *r.empty_choice);
        r.possible = facts->may.banks;
        if (!r.map || !r.bank || !r.live || !r.work || !r.empty_choice) r.reason = "allocation";
    }
    if (!r.reason) r.reason = plan_banks(&r, facts->may.banks & ~shared, bindings, count);
    if (!r.reason) r.reason = plan(&r);
    if (!r.reason) live_values(&r);
    if (!r.reason) emit_module(&r);
    free(r.map);
    free(r.bank);
    free(r.live);
    free(r.work);
    free(r.empty_choice);
    free(r.m.id);
    if (r.reason) {
        free(r.words);
        return (VkPreviousModule){.reason = r.reason};
    }
    return (VkPreviousModule){.words = r.words, .count = r.used, .is_static = !facts->may.banks};
}
