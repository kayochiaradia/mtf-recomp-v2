// Read the translated vertex interface and its explicit buffer layout without changing the module.
#include <stdlib.h>
#include <string.h>
#include "vk_position_module.h"

static unsigned byte_size(const PositionModule *m, uint32_t type) {
    const uint32_t *t = m->id[type].def;
    if (!t) return 0;
    unsigned count = 1;
    if (sp_op(t) == SpVector) {
        count = t[3];
        t = m->id[t[2]].def;
    }
    if (!t || (sp_op(t) != SpInt && sp_op(t) != SpFloat) || t[2] > 64 || t[2] % 8) return 0;
    return count * (t[2] / 8);
}

// Matrix layout decorates the containing struct member, including when arrays intervene.
static uint32_t member_layout(const PositionModule *m, uint32_t type, uint32_t member, PositionLayout *layout) {
    const uint32_t *w = m->shader->spv;
    uint32_t offset = UINT32_MAX;
    *layout = (PositionLayout){0};
    for (size_t at = 5; at < m->declarations; at += sp_len(w + at)) {
        const uint32_t *i = w + at;
        if (sp_op(i) != SpMember || sp_len(i) < 4 || i[1] != type || i[2] != member) continue;
        if (i[3] == 4) layout->row_major = 1;
        if (i[3] == 7 && sp_len(i) == 5) layout->matrix_stride = i[4];
        if (i[3] == 35 && sp_len(i) == 5) offset = i[4];
    }
    return offset;
}

static int literal(const PositionModule *m, uint32_t id, uint32_t *value) {
    const uint32_t *i = m->id[id].def;
    if (!i || sp_op(i) != SpConstant || sp_len(i) != 4) return 0;
    const uint32_t *type = m->id[i[1]].def;
    if (!type || sp_op(type) != SpInt || type[2] != 32) return 0;
    *value = i[3];
    return 1;
}

// Half-open extent of a fixed-layout load, including padding between elements. Zero widens to the whole bank.
static uint32_t extent(const PositionModule *m, uint32_t type, PositionLayout layout, unsigned depth) {
    const uint32_t *t = m->id[type].def;
    if (!t || depth > 32) return 0;
    uint32_t count, stride, last;
    switch (sp_op(t)) {
    case SpStruct: {
        uint32_t end = 0;
        for (unsigned j = 2; j < sp_len(t); j++) {
            PositionLayout member;
            uint32_t at = member_layout(m, type, j - 2, &member);
            uint32_t size = extent(m, t[j], member, depth + 1);
            if (!size || at > UINT32_MAX - size) return 0;
            if (at + size > end) end = at + size;
        }
        return end;
    }
    case SpArray:
        if (!literal(m, t[3], &count)) return 0;
        stride = m->id[type].stride;
        last = extent(m, t[2], layout, depth + 1);
        break;
    case SpMatrix: {
        const uint32_t *col = m->id[t[2]].def;
        if (!col || sp_op(col) != SpVector) return 0;
        stride = layout.matrix_stride;
        count = layout.row_major ? col[3] : t[3];
        last = byte_size(m, col[2]) * (layout.row_major ? t[3] : col[3]);
        break;
    }
    case SpVector:
        count = t[3];
        last = byte_size(m, t[2]);
        stride = layout.component_stride ? layout.component_stride : last;
        break;
    default:
        return byte_size(m, type);
    }
    uint64_t bytes = count ? (uint64_t)(count - 1) * stride + last : 0;
    return stride && last && bytes <= UINT32_MAX ? (uint32_t)bytes : 0;
}

// Unknown layouts, offsets and arithmetic overflow widen the access to the whole bank.
static int chain(PositionModule *m, const uint32_t *i) {
    PositionId *p = &m->id[i[2]], *base = &m->id[i[3]];
    if (sp_storage(m, i[3]) == UINT32_MAX) return 0;
    uint32_t type = m->id[base->type].def[3];
    p->layout = base->layout;
    p->root = base->root;
    p->offset = base->offset;
    p->lanes = base->lanes;
    p->member_pending = base->member_pending;
    for (unsigned j = 4; j < sp_len(i); j++) {
        if (!sp_id(m, i[j])) return 0;
        uint32_t index = 0;
        int known = literal(m, i[j], &index);
        const uint32_t *t = m->id[type].def;
        if (!t) return 0;
        uint64_t delta = UINT32_MAX;
        if (sp_op(t) == SpStruct) {
            if (!known || index >= sp_len(t) - 2) return 0;
            if (p->member_pending) {
                p->lanes = index == m->id[type].position_member ? 15 : 0;
                p->member_pending = 0;
            }
            if (p->offset != UINT32_MAX) delta = member_layout(m, type, index, &p->layout);
            type = t[2 + index];
        } else if (sp_op(t) == SpVector || sp_op(t) == SpArray || sp_op(t) == SpRuntimeArray || sp_op(t) == SpMatrix) {
            unsigned stride = m->id[type].stride;
            if (sp_op(t) == SpMatrix) {
                const uint32_t *col = m->id[t[2]].def;
                if (!col || sp_op(col) != SpVector) return 0;
                stride = p->layout.matrix_stride;
                if (p->layout.row_major && stride) {
                    p->layout.component_stride = stride;
                    stride = byte_size(m, col[2]);
                }
            } else if (sp_op(t) == SpVector) {
                stride = p->layout.component_stride ? p->layout.component_stride : byte_size(m, t[2]);
            }
            if (known && stride) delta = (uint64_t)stride * index;
            if (p->lanes && known && sp_op(t) == SpVector) {
                if (index >= 4) return 0;
                p->lanes = 1u << index;
            }
            type = t[2];
        } else
            return 0;
        // UINT32_MAX is reserved for an unknown offset.
        p->offset = delta >= UINT32_MAX - p->offset ? UINT32_MAX : p->offset + (uint32_t)delta;
    }
    return sp_storage(m, i[2]) != UINT32_MAX && m->id[p->type].def[3] == type;
}

static int decorate(PositionModule *m, const uint32_t *i, unsigned op, unsigned n) {
    if (n < (op == SpMember ? 4u : 3u) || !sp_id(m, i[1])) return 0;
    PositionId *p = &m->id[i[1]];
    if (op == SpMember) {
        if (n == 5 && i[3] == 11 && !i[4]) p->position_member = i[2];
    } else if (n == 4) {
        switch (i[2]) {
        case 6:
            p->stride = i[3];
            break;
        case 11:
            p->builtin = i[3];
            break;
        case 30:
            p->location = i[3];
            break;
        case 33:
            p->binding = i[3];
            break;
        case 34:
            p->set = i[3];
            break;
        }
    }
    return 1;
}

static int declaration(PositionModule *m, const uint32_t *i, unsigned op, unsigned n) {
    switch (op) {
    case SpFloat:
        return n == 3;
    case SpInt:
        return n == 4;
    case SpVector:
        return n == 4 && sp_id(m, i[2]) && i[3] >= 2 && i[3] <= 4;
    case SpPointer:
        return n == 4 && sp_id(m, i[3]);
    case SpArray:
        return n == 4 && sp_id(m, i[2]) && sp_id(m, i[3]);
    case SpMatrix:
        return n == 4 && sp_id(m, i[2]) && i[3] >= 2 && i[3] <= 4;
    case SpRuntimeArray:
        return n == 3 && sp_id(m, i[2]);
    case SpStruct:
        for (unsigned j = 2; j < n; j++)
            if (!sp_id(m, i[j])) return 0;
    }
    return 1;
}

static int define(PositionModule *m, const uint32_t *i, uint32_t id, uint32_t type, uint32_t fn) {
    if (!sp_id(m, id) || m->id[id].def) return 0;
    PositionId *p = &m->id[id];
    p->def = i, p->type = type, p->owner = fn;
    unsigned op = sp_op(i), n = sp_len(i);
    if (op == SpVariable) {
        if (n < 4 || n > 5 || !type || !m->id[type].def || sp_op(m->id[type].def) != SpPointer ||
            sp_storage(m, id) != i[3])
            return 0;
        p->root = id;
        p->offset = i[3] == ScUniform || i[3] == ScStorage ? 0 : UINT32_MAX;
        p->member_pending = i[3] == ScOutput && m->id[m->id[type].def[3]].position_member != UINT32_MAX;
        p->lanes = i[3] == ScOutput && (!p->builtin || p->member_pending) ? 15 : 0;
        if (m->target_varying) {
            p->member_pending = 0;
            p->lanes = i[3] == ScOutput && p->location != UINT32_MAX && p->location == m->target_location ? 15 : 0;
        }
    } else if (op == SpChain || op == SpInBounds) {
        if (n < 4 || !sp_id(m, i[3]) || !chain(m, i)) return 0;
    } else if (op == SpCopy && sp_storage(m, id) != UINT32_MAX) {
        if (n != 4 || !sp_id(m, i[3])) return 0;
        PositionId *base = &m->id[i[3]];
        p->layout = base->layout;
        p->root = base->root, p->offset = base->offset, p->lanes = base->lanes,
        p->member_pending = base->member_pending;
    }
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#temporal-census
VkPositionReason vk_position_module(PositionModule *m, const VkShader *s) {
    const uint32_t *w = s->spv;
    if (!w) return POS_NO_MODULE;
    if (s->nspv < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 1000000 || w[4]) return POS_MODULE;
    m->shader = s, m->bound = w[3];
    m->id = calloc(m->bound, sizeof *m->id);
    if (!m->id) return POS_ALLOCATION;
    for (unsigned j = 0; j < m->bound; j++) {
        PositionId *p = &m->id[j];
        p->position_member = p->builtin = p->location = p->binding = UINT32_MAX;
    }
    uint32_t fn = 0;
    for (size_t k = 5; k < s->nspv;) {
        const uint32_t *i = w + k;
        unsigned n = sp_len(i), op = sp_op(i);
        if (!n || n > s->nspv - k) return POS_MODULE;
        if (op == SpEntry) {
            if (m->entry || n < 4 || i[1] || !sp_id(m, i[2])) return POS_ENTRY;
            m->entry = i[2];
        } else if ((op >= 73 && op <= 75) || op == 332) {
            return POS_UNSUPPORTED; // grouped or ID-valued decorations may supply interface or layout information
        } else if (op == SpMember || op == SpDecorate) {
            if (!decorate(m, i, op, n)) return POS_MODULE;
        } else if ((op >= SpVoid && op <= SpFunctionType) || op == SpImport || op == SpLabel) {
            if (n < 2 || !declaration(m, i, op, n) || !define(m, i, i[1], 0, fn)) return POS_MODULE;
        } else if (op == SpEnd) {
            if (!fn || n != 1) return POS_MODULE;
            fn = 0;
        } else {
            if (op == SpFunction) {
                if (fn || n != 5 || !sp_id(m, i[2]) || !sp_id(m, i[1]) || !m->id[i[1]].def) return POS_MODULE;
                fn = i[2];
                if (!m->declarations) m->declarations = k;
            }
            // A typed definition starts with a declared type. No literal on a control instruction is a type ID.
            if (n >= 3 && sp_id(m, i[1]) && m->id[i[1]].def && sp_op(m->id[i[1]].def) >= SpVoid &&
                sp_op(m->id[i[1]].def) <= SpFunctionType &&
                (op == SpUndef || fn || (op >= SpTrue && op <= SpVariable)) && !define(m, i, i[2], i[1], fn))
                return POS_MODULE;
        }
        k += n;
    }
    if (fn || w[s->nspv - 1] != (1u << 16 | SpEnd)) return POS_MODULE;
    return m->entry && m->id[m->entry].def && sp_op(m->id[m->entry].def) == SpFunction ? POS_OK : POS_ENTRY;
}

// doc: docs/dev/reference/vk-backend.md#temporal-census
void vk_position_source(const PositionModule *m, uint32_t root, uint32_t offset, uint32_t type, PositionLayout layout,
                        VkPositionFacts *out) {
    const PositionId *p = &m->id[root];
    unsigned storage = sp_storage(m, root);
    if (storage == ScInput) {
        if (p->location < 32) {
            const uint32_t *t = m->id[m->id[p->type].def[3]].def;
            // Arrays, matrices and wide vectors can occupy multiple input locations.
            unsigned bytes = byte_size(m, m->id[p->type].def[3]);
            if (t && bytes && bytes <= 16) {
                out->may.attributes |= 1u << p->location;
                return;
            }
        }
        const unsigned builtin[] = {42, 43, 4424, 4425, 4426};
        for (unsigned j = 0; j < 5; j++)
            if (p->builtin == builtin[j]) {
                out->may.builtins |= 1u << j;
                return;
            }
    } else if (!p->set && p->binding < VK_STAGE_BINDINGS) {
        for (int j = 0; j < m->shader->nbind; j++) {
            const VkBinding *b = &m->shader->bind[j];
            if (p->binding != b->binding) continue;
            if (b->kind == VKB_STORAGE || b->kind == VKB_TEXTURE || b->kind == VKB_IMAGE) {
                out->resources |= UINT64_C(1) << b->binding;
                return;
            }
            if ((b->kind == VKB_UNIFORM_BANK || b->kind == VKB_BANK_WORDS) && b->bank < 32) {
                unsigned bank = b->bank, size = offset == UINT32_MAX ? 0 : extent(m, type, layout, 0);
                uint32_t bit = 1u << bank;
                if (!size || offset > UINT32_MAX - size)
                    out->whole |= bit;
                else {
                    if (!(out->may.banks & bit) || offset < out->first[bank]) out->first[bank] = offset;
                    if (offset + size > out->end[bank]) out->end[bank] = offset + size;
                }
                out->may.banks |= bit;
                return;
            }
        }
    }
    out->may.reason = POS_RESOURCE;
}
