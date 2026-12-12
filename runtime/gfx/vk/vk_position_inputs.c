// Position is the transitive closure of a finite graph. Back edges (including memory and loop-carried phi
// operands) need no execution order: each newly reachable node enters the worklist exactly once.
#include <stdlib.h>
#include <string.h>
#include "vk_position_module.h"

typedef struct {
    uint32_t source, next;
} Edge;
typedef struct {
    uint32_t head;
    VkPositionReason failure;
    int visited;
} Node;
typedef struct {
    PositionModule m;
    Node *nodes;
    Edge *edges;
    uint32_t count, capacity, *queue, functions, lanes, scope;
    VkPositionReason error;
} Flow;

// Node 0 is Position. Each ID has separate nodes for its value, its memory contents, and its execution conditions. A label's memory node collects selectors for its phis.
static uint32_t memory(const Flow *f, uint32_t id) { return f->m.bound + id; }
static uint32_t control(const Flow *f, uint32_t fn) { return 2 * f->m.bound + fn; }
static uint32_t parents(const Flow *f, uint32_t fn) { return 3 * f->m.bound + fn; }

static void link_nodes(Flow *f, uint32_t to, uint32_t from) {
    if (f->error != POS_OK) return;
    if (f->count + 1 >= f->capacity) {
        if (f->capacity > UINT32_MAX / 2) {
            f->error = POS_ALLOCATION;
            return;
        }
        uint32_t cap = f->capacity ? f->capacity * 2 : 256;
        Edge *p = realloc(f->edges, (size_t)cap * sizeof *p);
        if (!p) {
            f->error = POS_ALLOCATION;
            return;
        }
        f->edges = p, f->capacity = cap;
    }
    Node *node = &f->nodes[to];
    f->edges[++f->count] = (Edge){from, node->head};
    node->head = f->count;
}

static int value(const Flow *f, uint32_t id) { return sp_id(&f->m, id) && f->m.id[id].type; }
static void operand(Flow *f, uint32_t to, uint32_t id) {
    if (value(f, id))
        link_nodes(f, to, id);
    else
        f->error = POS_MODULE;
}
static void operands(Flow *f, uint32_t to, const uint32_t *i, unsigned first, unsigned end) {
    for (unsigned j = first; j < end; j++) operand(f, to, i[j]);
}
static int label(const Flow *f, uint32_t fn, uint32_t id) {
    return sp_id(&f->m, id) && f->m.id[id].def && sp_op(f->m.id[id].def) == SpLabel && f->m.id[id].owner == fn;
}

// A Function pointer can only designate storage in its own invocation or a caller still on its stack.
// Compute the transitive callers once per function needing this fallback. Sibling calls have disjoint locals.
static void local_scope(Flow *f, uint32_t fn) {
    if (f->scope == fn) return;
    f->scope = fn;
    uint32_t *work = f->queue + f->m.bound;
    unsigned count = 1;
    work[0] = fn;
    f->nodes[parents(f, fn)].visited = (int)fn;
    for (unsigned j = 0; j < count; j++) {
        for (uint32_t e = f->nodes[parents(f, work[j])].head; e; e = f->edges[e].next) {
            uint32_t caller = f->edges[e].source;
            Node *node = &f->nodes[parents(f, caller)];
            if (node->visited == (int)fn) continue;
            node->visited = (int)fn;
            work[count++] = caller;
        }
    }
}

// Unknown pointer bases keep possible variables in the same storage class, including actual arguments in the caller.
// The pointer value itself retains the selectors/indices that chose the address.
static void access(Flow *f, uint32_t block, uint32_t ptr, uint32_t data, int store) {
    unsigned storage = sp_storage(&f->m, ptr);
    if (storage == UINT32_MAX) {
        f->error = POS_POINTER;
        return;
    }
    const PositionId *p = &f->m.id[ptr];
    unsigned pointee = f->m.id[p->type].def[3];
    if ((store || sp_op(f->m.id[data].def) == SpLoad) && f->m.id[data].type != pointee) {
        f->error = POS_MODULE;
        return;
    }
    int found = 0;
    if (!p->root && storage == ScFunction) local_scope(f, store ? f->m.id[block].owner : f->m.id[data].owner);
    for (uint32_t j = p->root ? p->root : 1; j < f->m.bound; j++) {
        PositionId *v = &f->m.id[j];
        if (v->root == j && sp_storage(&f->m, j) == storage) {
            if (!p->root && storage == ScFunction && f->nodes[parents(f, v->owner)].visited != (int)f->scope) continue;
            found = 1;
            if (store) {
                if (storage != ScOutput && storage != ScPrivate && storage != ScFunction) {
                    f->error = POS_MEMORY; // external descriptors may alias each other
                    return;
                }
                uint32_t dest = memory(f, j);
                operand(f, dest, data);
                operand(f, dest, ptr);
                link_nodes(f, dest, control(f, block));
                unsigned lanes = p->root ? p->lanes : v->lanes;
                if (lanes) {
                    // The output block can also contain unrelated varyings. Only candidate Position stores are sinks.
                    operand(f, 0, data);
                    operand(f, 0, ptr);
                    link_nodes(f, 0, control(f, block));
                    f->lanes |= lanes;
                }
            } else if (storage == ScPrivate || storage == ScFunction || storage == ScOutput)
                link_nodes(f, data, memory(f, j));
        }
        if (p->root) break;
    }
    if (!found) f->error = POS_POINTER;
}

static void enqueue(Flow *f, uint32_t fn) {
    if (!f->m.id[fn].reachable) {
        f->m.id[fn].reachable = 1;
        f->queue[f->functions++] = fn;
    }
}

static void call(Flow *f, uint32_t block, const uint32_t *i, unsigned n) {
    if (n < 4 || !value(f, i[3]) || sp_op(f->m.id[i[3]].def) != SpFunction) {
        f->error = POS_CALL;
        return;
    }
    uint32_t target = i[3];
    enqueue(f, target);
    // Function IDs have no variable contents. Use that adjacency list to check the reachable call graph.
    link_nodes(f, memory(f, f->m.id[block].owner), target);
    f->m.id[target].callers++;
    link_nodes(f, i[2], target); // returns from every call site share one summary
    link_nodes(f, control(f, target), control(f, block));
    const uint32_t *param = f->m.id[target].def + 5;
    unsigned j = 4;
    while (sp_op(param) == SpParameter) {
        if (j >= n || sp_len(param) != 3 || !value(f, param[2]) || !value(f, i[j]) || f->m.id[i[j]].type != param[1]) {
            f->error = POS_CALL;
            return;
        }
        operand(f, param[2], i[j++]);
        param += sp_len(param);
    }
    if (j != n || i[1] != f->m.id[target].type) f->error = POS_CALL;
    operands(f, i[2], i, 4, n);
}

// SPIR-V operands include literal indices, component masks and labels. Only ID operands are graph edges.
static unsigned math_words(unsigned op) {
    if (op == 77 || op == 86 || op == 103 || op == 105 || (op >= 128 && op <= 152) || (op >= 161 && op <= 167) ||
        (op >= 170 && op <= 191) || (op >= 194 && op <= 199))
        return 5;
    if (op == 78 || op == 169 || op == 202 || op == 203) return 6;
    if (op == 201) return 7;
    return 4;
}
static void expression(Flow *f, const uint32_t *i, unsigned op, unsigned n) {
    unsigned first = 3, end = n;
    uint32_t id = i[2];
    if (op == SpExt) {
        if (n < 6 || !sp_id(&f->m, i[3])) {
            f->error = POS_MODULE;
            return;
        }
        const uint32_t *set = f->m.id[i[3]].def;
        if (!set || sp_op(set) != SpImport || sp_len(set) != 6 || memcmp(set + 2, "GLSL.std.450", 13) || i[4] == 35 ||
            i[4] == 51 || i[4] > 81) {
            f->error = POS_UNSUPPORTED;
            return;
        }
        first = 5;
    } else if (op == SpLoad || op == SpLength) {
        if (n < 4 || (op == SpLength && n != 5) || !value(f, i[3])) {
            f->error = POS_MODULE;
            return;
        }
        access(f, f->m.id[id].owner, i[3], id, 0);
        end = 4;
    } else if (op == SpExtract || op == SpInsert || op == SpShuffle) {
        end = op == SpExtract ? 4 : 5;
        if (n <= end) {
            f->error = POS_MODULE;
            return;
        }
    } else if (op >= 87 && op <= 98) {
        // Sampling/fetch/gather: image, coordinate, optional Dref/component, then an image-operands literal
        // followed by IDs (LOD, gradients, offsets, sample, ...). OpImageWrite is handled as a side effect.
        unsigned mask = op == 89 || op == 90 || op == 93 || op == 94 || op == 96 || op == 97 ? 6 : 5;
        if (n < mask) {
            f->error = POS_MODULE;
            return;
        }
        operands(f, id, i, first, mask);
        first = mask + 1;
    } else if (op == SpUndef || (op >= 117 && op <= 123) || (op >= 333 && op <= 366)) {
        // Unmodelled pure definitions (e.g. subgroup results): only a use reaching Position prevents a proof.
        f->nodes[id].failure = POS_UNSUPPORTED;
        return;
    } else if (op == SpConstruct || op == SpChain || op == SpInBounds || op == SpPtrChain || op == SpInBoundsPtrChain) {
        if (n < 4) {
            f->error = POS_MODULE;
            return;
        }
    } else if ((op >= 77 && op <= 86) || (op >= 100 && op <= 107) || (op >= 109 && op <= 116) || op == 124 ||
               (op >= 126 && op <= 152) || (op >= 154 && op <= 191) || (op >= 194 && op <= 205) ||
               (op >= 207 && op <= 215)) {
        if (n != math_words(op)) {
            f->error = POS_MODULE;
            return;
        }
    } else {
        // An unfamiliar instruction might write through a pointer even if nobody uses its result.
        f->error = POS_UNSUPPORTED;
        return;
    }
    operands(f, id, i, first, end);
}

// Validate the edge labels. With a proposed forward merge, also prove that all edges move towards it.
static int edges(Flow *f, uint32_t fn, const uint32_t *i, const uint32_t *merge) {
    unsigned op = sp_op(i), n = sp_len(i), first = op == SpBranch ? 1 : 2, step = 1, end = n;
    if (op == SpSwitch && n >= 3 && value(f, i[1])) {
        const uint32_t *type = f->m.id[f->m.id[i[1]].type].def;
        if (!type || sp_op(type) != SpInt || !type[2] || type[2] > 64) return 0;
        step = type[2] > 32 ? 3 : 2;
        if ((n - 3) % step) return 0;
    } else if (op == SpConditional && (n == 4 || n == 6)) {
        end = 4; // optional branch weights
    } else if (op != SpBranch || n != 2) return 0;
    for (unsigned j = first; j < end; j += step) {
        if (!label(f, fn, i[j])) return 0;
        const uint32_t *to = f->m.id[i[j]].def;
        if (merge && (to <= i || to > merge)) return 0;
    }
    return 1;
}

// In a closed forward selection, every path reaches the merge. Only definitions inside it and the merge's
// phis can acquire this selector. For early exits, backward edges or loops, retain the whole function's guard.
static void selection(Flow *f, uint32_t fn, uint32_t merge_id, const uint32_t *branch) {
    const uint32_t *merge = merge_id ? f->m.id[merge_id].def : NULL;
    if (merge && merge > branch) {
        for (const uint32_t *i = branch; i < merge; i += sp_len(i)) {
            unsigned op = sp_op(i);
            if (op >= SpBranch && op <= SpUnreachable && !edges(f, fn, i, merge)) {
                merge = NULL;
                break;
            }
        }
        if (merge) {
            for (const uint32_t *i = branch; i < merge; i += sp_len(i))
                if (sp_op(i) == SpLabel) operand(f, control(f, i[1]), branch[1]);
            operand(f, memory(f, merge_id), branch[1]); // labels use this node for phi selectors
            return;
        }
    }
    operand(f, control(f, fn), branch[1]);
}

static void instruction(Flow *f, uint32_t fn, uint32_t block, uint32_t merge, const uint32_t *i) {
    unsigned op = sp_op(i), n = sp_len(i);
    uint32_t conditions = control(f, block);
    switch (op) {
    case 0: case 8: case 317: case SpParameter: case SpLabel: case SpReturn: case SpUnreachable: return;
    case SpLoop: case SpSelection:
        if (n < 3 || !label(f, fn, i[1]) || (op == SpLoop && (n < 4 || !label(f, fn, i[2])))) f->error = POS_MODULE;
        return;
    case SpBranch: case SpConditional: case SpSwitch:
        if (!edges(f, fn, i, NULL)) f->error = POS_MODULE;
        else if (op != SpBranch) selection(f, fn, merge, i);
        return;
    case 63:
    case 64:
    case SpImageWrite:
        f->error = POS_MEMORY;
        return;
    case SpStore:
        if (n < 3 || !value(f, i[1]) || !value(f, i[2])) {
            f->error = POS_MODULE;
            return;
        }
        access(f, block, i[1], i[2], 1);
        return;
    case SpReturnValue:
        if (n != 2) {
            f->error = POS_MODULE;
            return;
        }
        operand(f, fn, i[1]);
        link_nodes(f, fn, conditions);
        return;
    }
    if (n < 3 || !value(f, i[2]) || f->m.id[i[2]].def != i) {
        f->error = POS_UNSUPPORTED;
        return;
    }
    link_nodes(f, i[2], conditions);
    if (op == SpCall)
        call(f, block, i, n);
    else if (op == SpVariable) {
        if (n == 5) operand(f, memory(f, i[2]), i[4]);
    } else if (op == SpPhi) {
        if (n < 5 || !(n % 2)) {
            f->error = POS_MODULE;
            return;
        }
        for (unsigned j = 3; j < n; j += 2) {
            if (!label(f, fn, i[j + 1])) {
                f->error = POS_MODULE;
                return;
            }
            operand(f, i[2], i[j]);
        }
        link_nodes(f, i[2], memory(f, block));
    } else
        expression(f, i, op, n);
}

// Vulkan shader calls must be acyclic. Strip incoming edges iteratively so a malformed module cannot recurse.
static int acyclic(Flow *f) {
    uint32_t *ready = f->queue + f->m.bound;
    unsigned count = 0;
    for (unsigned j = 0; j < f->functions; j++)
        if (!f->m.id[f->queue[j]].callers) ready[count++] = f->queue[j];
    for (unsigned j = 0; j < count; j++) {
        for (uint32_t e = f->nodes[memory(f, ready[j])].head; e; e = f->edges[e].next) {
            uint32_t target = f->edges[e].source;
            if (!--f->m.id[target].callers) ready[count++] = target;
        }
    }
    return count == f->functions;
}

static void graph(Flow *f) {
    enqueue(f, f->m.entry);
    // Index calls before resolving pointer parameters, including call sites appearing later in the module.
    for (size_t k = f->m.declarations; k < f->m.shader->nspv;) {
        const uint32_t *i = f->m.shader->spv + k;
        if (sp_op(i) == SpCall && sp_len(i) >= 4 && value(f, i[2]) && value(f, i[3]))
            link_nodes(f, parents(f, i[3]), f->m.id[i[2]].owner);
        k += sp_len(i);
    }
    for (uint32_t j = 1; j < f->m.bound; j++) {
        const PositionId *p = &f->m.id[j];
        if (p->owner || !p->type) continue;
        const uint32_t *i = p->def;
        unsigned op = sp_op(i);
        if (op == SpVariable) {
            if (sp_len(i) == 5) operand(f, memory(f, j), i[4]);
        } else if (op == SpComposite)
            operands(f, j, i, 3, sp_len(i));
        else if (op != SpConstant && op != SpNull && op != SpTrue && op != SpFalse)
            f->nodes[j].failure = POS_UNSUPPORTED;
    }
    for (uint32_t j = 0; j < f->functions && f->error == POS_OK; j++) {
        uint32_t fn = f->queue[j];
        uint32_t block = 0, merge = 0;
        int labelled = 0;
        for (const uint32_t *i = f->m.id[fn].def + 5; sp_op(i) != SpEnd && f->error == POS_OK; i += sp_len(i)) {
            unsigned op = sp_op(i);
            if (op == SpLabel) {
                if (block || sp_len(i) != 2) {
                    f->error = POS_MODULE;
                    break;
                }
                labelled = 1;
                block = i[1];
                merge = 0;
                link_nodes(f, control(f, block), control(f, fn));
            } else if (!block && op != SpParameter && op != 8 && op != 317) {
                f->error = POS_MODULE;
                break;
            }
            instruction(f, fn, block, merge, i);
            if (op == SpSelection && f->error == POS_OK) merge = i[1];
            if (op >= SpBranch && op <= SpUnreachable) block = 0;
        }
        if (f->error == POS_OK && (block || !labelled)) f->error = POS_MODULE;
    }
}

static void sources(const Flow *f, uint32_t id, VkPositionFacts *out) {
    const PositionId *p = &f->m.id[id];
    const uint32_t *i = p->def;
    if (!i || (sp_op(i) != SpLoad && sp_op(i) != SpLength)) return;
    const PositionId *ptr = &f->m.id[i[3]];
    unsigned storage = sp_storage(&f->m, i[3]);
    if (storage == ScPrivate || storage == ScFunction || storage == ScOutput) return;
    uint32_t offset = sp_op(i) == SpLength ? UINT32_MAX : ptr->offset;
    if (ptr->root)
        vk_position_source(&f->m, ptr->root, offset, i[1], ptr->layout, out);
    else
        for (uint32_t j = 1; j < f->m.bound; j++)
            if (f->m.id[j].root == j && sp_storage(&f->m, j) == storage)
                vk_position_source(&f->m, j, UINT32_MAX, i[1], ptr->layout, out);
}

static void closure(Flow *f, VkPositionFacts *out) {
    uint32_t count = 1;
    f->queue[0] = 0;
    f->nodes[0].visited = 1;
    for (uint32_t k = 0; k < count && out->may.reason == POS_OK; k++) {
        uint32_t id = f->queue[k];
        Node *p = &f->nodes[id];
        if (p->failure != POS_OK) {
            out->may.reason = p->failure;
            return;
        }
        if (id < f->m.bound)
            sources(f, id, out);
        else if (id < 2 * f->m.bound && !p->head) {
            const PositionId *variable = &f->m.id[id - f->m.bound];
            if (sp_op(variable->def) != SpLabel && (!variable->owner || f->m.id[variable->owner].reachable)) {
                out->may.reason = POS_MEMORY;
                return;
            }
        }
        for (uint32_t e = p->head; e; e = f->edges[e].next) {
            uint32_t src = f->edges[e].source;
            if (f->nodes[src].visited) continue;
            f->nodes[src].visited = 1;
            f->queue[count++] = src;
        }
    }
}

// doc: docs/dev/reference/vk-backend.md#temporal-census
static VkPositionFacts inputs(const VkShader *vs, int varying, uint32_t location) {
    Flow f = {.m = {.target_location = location, .target_varying = varying}};
    VkPositionFacts out = {0};
    f.error = vk_position_module(&f.m, vs);
    if (f.error == POS_OK) {
        uint32_t n = 4 * f.m.bound;
        f.nodes = calloc(n, sizeof *f.nodes);
        f.queue = malloc(n * sizeof *f.queue);
        if (!f.nodes || !f.queue)
            f.error = POS_ALLOCATION;
        else {
            for (uint32_t i = 0; i < n; i++) f.nodes[i].failure = POS_OK;
            graph(&f);
            if (f.error == POS_OK && !acyclic(&f)) f.error = POS_CALL;
            if (f.error == POS_OK && f.lanes != 15) f.error = POS_INCOMPLETE;
        }
    }
    out.may.reason = f.error;
    if (f.error == POS_OK) closure(&f, &out);
    free(f.queue);
    free(f.nodes);
    free(f.edges);
    free(f.m.id);
    if (!varying)
        out.exact = (f.error == POS_MODULE || f.error == POS_ENTRY) ? (VkPositionInputs){.reason = f.error}
                                                                    : vk_position_exact(vs);
    return out;
}

VkPositionFacts vk_position_inputs(const VkShader *vs) { return inputs(vs, 0, 0); }

VkPositionFacts vk_position_output_inputs(const VkShader *vs, uint32_t location) { return inputs(vs, 1, location); }

const char *vk_position_reason(VkPositionReason reason) {
    static const char *const reasons[] = {[POS_NO_MODULE] = "no-module",
                                          [POS_OK] = "ok",
                                          [POS_UNSUPPORTED] = "unsupported-value",
                                          [POS_MODULE] = "invalid-module",
                                          [POS_ALLOCATION] = "allocation",
                                          [POS_ENTRY] = "entry-point",
                                          [POS_CALL] = "function-call",
                                          [POS_LOOP] = "loop",
                                          [POS_BRANCH] = "branch",
                                          [POS_PHI] = "phi",
                                          [POS_POINTER] = "pointer",
                                          [POS_INDEX] = "dynamic-index",
                                          [POS_MEMORY] = "memory",
                                          [POS_RESOURCE] = "resource",
                                          [POS_INCOMPLETE] = "incomplete-position"};
    return reasons[reason];
}
