// Check both output dependency graphs, the unmodified current body, and every write in the cloned body.
#include <stdlib.h>
#include <string.h>
#include "selftest.h"
#include "test_vk_previous.h"
#include "vk/vk_position_module.h"

static void structure(const VkShader *original, const VkShader *variant, const VkPreviousBinding *table, size_t count,
                      uint32_t possible) {
    PositionModule before = {0}, after = {0};
    VkPositionReason a = vk_position_module(&before, original), b = vk_position_module(&after, variant);
    CHECK_EQ(a, POS_OK);
    CHECK_EQ(b, POS_OK);
    if (a == POS_OK && b == POS_OK) {
        size_t nw = original->nspv - before.declarations;
        const uint32_t *fn = after.id[before.entry].def;
        const uint32_t *start = variant->spv + after.declarations;
        size_t pos = 5;
        for (size_t k = 5; k < before.declarations; k += sp_len(original->spv + k)) {
            const uint32_t *i = original->spv + k;
            if (sp_op(i) == SpEntry || sp_op(i) == 16) continue;
            while (pos < after.declarations &&
                   (variant->spv[pos] != *i || memcmp(variant->spv + pos, i, sp_len(i) * 4)))
                pos += sp_len(variant->spv + pos);
            CHECK(pos < after.declarations);
            if (pos < after.declarations) pos += sp_len(i);
        }
        CHECK(!memcmp(start, original->spv + before.declarations, nw * 4));
        CHECK(fn && after.entry != before.entry);
        const uint32_t *wrapper = after.id[after.entry].def;
        CHECK(wrapper && sp_op(wrapper + 5) == SpLabel && sp_op(wrapper + 7) == SpCall && wrapper[10] == before.entry &&
              sp_op(wrapper + 11) == SpCall && wrapper[14] >= before.bound && sp_op(wrapper + 15) == SpReturn);
        CHECK(after.id[after.bound - 1].def != NULL);
        uint32_t varying = 0;
        for (uint32_t id = before.bound; id < after.bound; id++)
            if (after.id[id].location == 12) varying = id;
        CHECK(varying && sp_storage(&after, varying) == ScOutput);
        unsigned invariant = 0, precise = 0, new_invariant = 0, new_precise = 0;
        for (size_t k = 5; k < after.declarations; k += sp_len(variant->spv + k)) {
            const uint32_t *i = variant->spv + k;
            if (sp_op(i) != SpDecorate) continue;
            if (i[1] < before.bound) {
                invariant += i[2] == 18;
                precise += i[2] == 42;
            } else {
                new_invariant += i[1] == varying && i[2] == 18;
                new_precise += i[2] == 42;
                CHECK(i[2] != 35 && i[2] != 36 && i[2] != 37);
            }
        }
        CHECK_EQ(new_invariant, invariant);
        CHECK_EQ(new_precise, precise);
        for (size_t t = 0; t < count; t++) {
            uint32_t old_type = 0, new_type = 0;
            for (uint32_t id = 1; id < after.bound; id++) {
                const PositionId *p = &after.id[id];
                if (p->root != id) continue;
                if (id < before.bound && !p->set && p->binding == table[t].source_binding) old_type = p->type;
                if (id >= before.bound && p->set == table[t].set && p->binding == table[t].binding) new_type = p->type;
            }
            CHECK(old_type && old_type == new_type);
        }
        unsigned stores = 0;
        for (const uint32_t *i = start + nw; i < variant->spv + variant->nspv; i += sp_len(i)) {
            if (sp_op(i) == SpLoad || sp_op(i) == SpLength) {
                const PositionId *base = &after.id[after.id[i[3]].root];
                for (int j = 0; j < original->nbind; j++) {
                    const VkBinding *b = &original->bind[j];
                    if ((b->kind == VKB_UNIFORM_BANK || b->kind == VKB_BANK_WORDS) && base->binding == b->binding &&
                        base->set == 0)
                        CHECK(possible & (1u << b->bank));
                }
            }
            if (sp_op(i) != SpStore) continue;
            uint32_t root = after.id[i[1]].root;
            if (!root) {
                // A pointer parameter or a selected pointer: only clones of Function variables reach the clone's calls.
                CHECK_EQ(sp_storage(&after, i[1]), ScFunction);
                continue;
            }
            CHECK(root >= before.bound);
            if (sp_storage(&after, i[1]) == ScOutput) {
                CHECK_EQ(root, varying);
                stores++;
            }
        }
        CHECK(stores > 0);
    }
    free(before.id);
    free(after.id);
}

// A table moving every non-shared possible bank of the shader to binding + 16 in set zero.
static size_t full_table(const VkShader *shader, const VkPositionFacts *f, uint32_t shared, VkPreviousBinding *table) {
    size_t count = 0;
    for (int j = 0; j < shader->nbind; j++) {
        const VkBinding *b = &shader->bind[j];
        if ((b->kind != VKB_UNIFORM_BANK && b->kind != VKB_BANK_WORDS) || !((f->may.banks & ~shared) & (1u << b->bank)))
            continue;
        table[count++] = (VkPreviousBinding){b->bank, b->binding, 0, 16 + b->binding};
    }
    return count;
}

VkPreviousModule st_previous_try(VkShader shader, uint32_t shared, VkPositionReason *analysis) {
    VkPositionFacts f = vk_position_inputs(&shader);
    VkPreviousBinding table[16];
    *analysis = f.may.reason;
    return vk_spirv_previous(&shader, &f, shared, table, full_table(&shader, &f, shared, table), 12);
}

// strict: the rewrite must succeed. Otherwise a refusal with a reason is as good as a proven module.
static void check_variant(VkShader shader, uint32_t shared, int strict) {
    VkPositionFacts f = vk_position_inputs(&shader);
    VkPreviousBinding table[16];
    VkBinding meta[32];
    size_t count = 0;
    if (!strict && f.may.reason != POS_OK) return;
    CHECK_EQ(f.may.reason, POS_OK);
    if (shader.nbind) memcpy(meta, shader.bind, shader.nbind * sizeof *meta);
    for (int j = 0; j < shader.nbind; j++) {
        VkBinding b = meta[j];
        if ((b.kind != VKB_UNIFORM_BANK && b.kind != VKB_BANK_WORDS) || !((f.may.banks & ~shared) & (1u << b.bank)))
            continue;
        table[count] = (VkPreviousBinding){b.bank, b.binding, 0, 16 + b.binding};
        b.binding += 16;
        b.bank += 16; // disjoint labels let the analysis detect even one accidental current-bank read
        meta[shader.nbind + count++] = b;
    }
    VkPreviousModule v = vk_spirv_previous(&shader, &f, shared, table, count, 12);
    if (!strict && !v.words) {
        CHECK(v.reason && !v.count);
        return;
    }
    CHECK(v.words && !v.reason);
    if (!v.words) return;
    CHECK_EQ(v.is_static, !f.may.banks);
    VkPreviousModule again = vk_spirv_previous(&shader, &f, shared, table, count, 12);
    CHECK(again.words && again.count == v.count && !memcmp(v.words, again.words, v.count * 4));
    free(again.words);
    VkShader variant = {.spv = v.words, .nspv = v.count, .bind = meta, .nbind = shader.nbind + (int)count};
    structure(&shader, &variant, table, count, f.may.banks);
    VkPositionFacts cur = vk_position_inputs(&variant), prev = vk_position_output_inputs(&variant, 12);
    CHECK_EQ(cur.may.reason, POS_OK);
    CHECK_EQ(prev.may.reason, POS_OK);
    CHECK_EQ(cur.may.banks, f.may.banks);
    CHECK_EQ(prev.may.banks, shared | ((f.may.banks & ~shared) << 16));
    CHECK_EQ(cur.may.attributes, f.may.attributes);
    CHECK_EQ(prev.may.attributes, f.may.attributes);
    CHECK_EQ(cur.may.builtins, f.may.builtins);
    CHECK_EQ(prev.may.builtins, f.may.builtins);
    CHECK_EQ(prev.resources, f.resources);
    if (count) {
        for (size_t j = 0; j < count; j++) table[j].set = 2;
        VkPreviousModule other = vk_spirv_previous(&shader, &f, shared, table, count, 12);
        CHECK(other.words && other.count == v.count);
        // Only the cloned DescriptorSet literals may differ from the module whose provenance we proved.
        size_t sets = 0;
        for (size_t k = 5; other.words && other.count == v.count && k < v.count; k += sp_len(v.words + k)) {
            const uint32_t *i = v.words + k;
            if (sp_op(i) == SpDecorate && i[1] >= shader.spv[3] && i[2] == 34) {
                CHECK(!memcmp(i, other.words + k, 12) && other.words[k + 3] == 2);
                sets++;
            } else
                CHECK(!memcmp(i, other.words + k, sp_len(i) * 4));
        }
        CHECK_EQ(sets, count);
        free(other.words);
    }
    free(v.words);
}

void st_previous(VkShader shader, uint32_t shared) { check_variant(shader, shared, 1); }

void st_previous_any(VkShader shader) { check_variant(shader, 0, 0); }

static void refused(VkPreviousModule v, const char *reason) {
    CHECK(!v.words && !v.count && v.reason && !strcmp(v.reason, reason));
    free(v.words);
}

void st_previous_refusals(VkShader shader) {
    VkPositionFacts f = vk_position_inputs(&shader);
    VkPreviousBinding table = {.bank = shader.bind[0].bank, .source_binding = shader.bind[0].binding, .binding = 16};
    refused(vk_spirv_previous(&shader, &f, 0, NULL, 0, 12), "missing previous binding");
    refused(vk_spirv_previous(&shader, &f, 0, &table, 1, 0), "output location collision");
    table.binding = shader.bind[0].binding;
    refused(vk_spirv_previous(&shader, &f, 0, &table, 1, 12), "descriptor collision");
    table.binding = 65536;
    refused(vk_spirv_previous(&shader, &f, 0, &table, 1, 12), "binding overflow");
    table.binding = 16;
    table.source_binding++;
    refused(vk_spirv_previous(&shader, &f, 0, &table, 1, 12), "missing source descriptor");
    refused(vk_spirv_previous(&shader, &f, f.may.banks, &table, 1, 12), "unexpected bank");
    refused(vk_spirv_previous(&shader, &f, 0, NULL, 1, 12), "invalid request");
    // Copy the entire gl_PerVertex block back before return. Its fields cannot all be redirected into a vec4.
    size_t n = shader.nspv;
    uint32_t *copy = malloc((n + 7) * sizeof *copy);
    CHECK(copy != NULL);
    if (!copy) return;
    memcpy(copy, shader.spv, (n - 2) * 4);
    uint32_t temp = copy[3]++;
    uint32_t read[] = {4u << 16 | SpLoad, 0xb, temp, 0xd, 3u << 16 | SpStore, 0xd, temp};
    memcpy(copy + n - 2, read, sizeof read);
    memcpy(copy + n + 5, shader.spv + n - 2, 8);
    shader.spv = copy;
    shader.nspv += 7;
    f = vk_position_inputs(&shader);
    CHECK_EQ(f.may.reason, POS_OK);
    refused(vk_spirv_previous(&shader, &f, f.may.banks, NULL, 0, 12), "unsupported Position pointer");
    copy[3] = UINT32_MAX;
    refused(vk_spirv_previous(&shader, &f, 0, NULL, 0, 12), "id bound overflow");
    free(copy);
    f.may.reason = POS_MEMORY;
    refused(vk_spirv_previous(&shader, &f, 0, NULL, 0, 12), "unknown position inputs");
}
