// A synthetic position slice and replay recorder, with two rectangles, depth-only shadow and a late HUD.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "selftest.h"
#include "test_vk_previous.h"
#include "vk/vk_temporal.h"

// glslc -O: gl_Position = location0 * binding0.x; varying_color = binding1.y (two uniform vec4 blocks).
static uint32_t vertex[] = {
    0x7230203,  0x10000, 0xd000b, 0x22,    0x0,     0x20011, 0x1,     0x6000b, 0x1,        0x4c534c47, 0x6474732e,
    0x3035342e, 0x0,     0x3000e, 0x0,     0x1,     0x8000f, 0x0,     0x4,     0x6e69616d, 0x0,        0xd,
    0x11,       0x1c,    0x30047, 0xb,     0x2,     0x50048, 0xb,     0x0,     0xb,        0x0,        0x50048,
    0xb,        0x1,     0xb,     0x1,     0x50048, 0xb,     0x2,     0xb,     0x3,        0x50048,    0xb,
    0x3,        0xb,     0x4,     0x40047, 0x11,    0x1e,    0x0,     0x30047, 0x13,       0x2,        0x50048,
    0x13,       0x0,     0x23,    0x0,     0x40047, 0x15,    0x21,    0x0,     0x40047,    0x15,       0x22,
    0x0,        0x40047, 0x1c,    0x1e,    0x0,     0x30047, 0x1d,    0x2,     0x50048,    0x1d,       0x0,
    0x23,       0x0,     0x40047, 0x1f,    0x21,    0x1,     0x40047, 0x1f,    0x22,       0x0,        0x20013,
    0x2,        0x30021, 0x3,     0x2,     0x30016, 0x6,     0x20,    0x40017, 0x7,        0x6,        0x4,
    0x40015,    0x8,     0x20,    0x0,     0x4002b, 0x8,     0x9,     0x1,     0x4001c,    0xa,        0x6,
    0x9,        0x6001e, 0xb,     0x7,     0x6,     0xa,     0xa,     0x40020, 0xc,        0x3,        0xb,
    0x4003b,    0xc,     0xd,     0x3,     0x40015, 0xe,     0x20,    0x1,     0x4002b,    0xe,        0xf,
    0x0,        0x40020, 0x10,    0x1,     0x7,     0x4003b, 0x10,    0x11,    0x1,        0x3001e,    0x13,
    0x7,        0x40020, 0x14,    0x2,     0x13,    0x4003b, 0x14,    0x15,    0x2,        0x40020,    0x16,
    0x2,        0x7,     0x40020, 0x1a,    0x3,     0x7,     0x4003b, 0x1a,    0x1c,       0x3,        0x3001e,
    0x1d,       0x7,     0x40020, 0x1e,    0x2,     0x1d,    0x4003b, 0x1e,    0x1f,       0x2,        0x50036,
    0x2,        0x4,     0x0,     0x3,     0x200f8, 0x5,     0x4003d, 0x7,     0x12,       0x11,       0x50041,
    0x16,       0x17,    0x15,    0xf,     0x4003d, 0x7,     0x18,    0x17,    0x50085,    0x7,        0x19,
    0x12,       0x18,    0x50041, 0x1a,    0x1b,    0xd,     0xf,     0x3003e, 0x1b,       0x19,       0x50041,
    0x16,       0x20,    0x1f,    0xf,     0x4003d, 0x7,     0x21,    0x20,    0x3003e,    0x1c,       0x21,
    0x100fd,    0x10038,
};
// glslc -O: full-screen triangle from gl_VertexIndex, with four separate component stores.
static uint32_t fullscreen[] = {
    0x7230203, 0x10000, 0xd000b, 0x2a, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1, 0x7000f, 0x0, 0x4, 0x6e69616d,
    0x0, 0xd, 0x11, 0x30047, 0xb, 0x2, 0x50048, 0xb, 0x0, 0xb,
    0x0, 0x50048, 0xb, 0x1, 0xb, 0x1, 0x50048, 0xb, 0x2, 0xb,
    0x3, 0x50048, 0xb, 0x3, 0xb, 0x4, 0x40047, 0x11, 0xb, 0x2a,
    0x20013, 0x2, 0x30021, 0x3, 0x2, 0x30016, 0x6, 0x20, 0x40017, 0x7,
    0x6, 0x4, 0x40015, 0x8, 0x20, 0x0, 0x4002b, 0x8, 0x9, 0x1,
    0x4001c, 0xa, 0x6, 0x9, 0x6001e, 0xb, 0x7, 0x6, 0xa, 0xa,
    0x40020, 0xc, 0x3, 0xb, 0x4003b, 0xc, 0xd, 0x3, 0x40015, 0xe,
    0x20, 0x1, 0x4002b, 0xe, 0xf, 0x0, 0x40020, 0x10, 0x1, 0xe,
    0x4003b, 0x10, 0x11, 0x1, 0x4002b, 0xe, 0x13, 0x1, 0x4002b, 0xe,
    0x15, 0x2, 0x4002b, 0x6, 0x18, 0x40000000, 0x4002b, 0x6, 0x1a, 0x3f800000,
    0x4002b, 0x8, 0x1c, 0x0, 0x40020, 0x1d, 0x3, 0x6, 0x4002b, 0x6,
    0x25, 0x0, 0x4002b, 0x8, 0x26, 0x2, 0x4002b, 0x8, 0x28, 0x3,
    0x50036, 0x2, 0x4, 0x0, 0x3, 0x200f8, 0x5, 0x4003d, 0xe, 0x12,
    0x11, 0x500c4, 0xe, 0x14, 0x12, 0x13, 0x500c7, 0xe, 0x16, 0x14,
    0x15, 0x4006f, 0x6, 0x17, 0x16, 0x50085, 0x6, 0x19, 0x17, 0x18,
    0x50083, 0x6, 0x1b, 0x19, 0x1a, 0x60041, 0x1d, 0x1e, 0xd, 0xf,
    0x1c, 0x3003e, 0x1e, 0x1b, 0x500c7, 0xe, 0x20, 0x12, 0x15, 0x4006f,
    0x6, 0x21, 0x20, 0x50085, 0x6, 0x22, 0x21, 0x18, 0x50083, 0x6,
    0x23, 0x22, 0x1a, 0x60041, 0x1d, 0x24, 0xd, 0xf, 0x9, 0x3003e,
    0x24, 0x23, 0x60041, 0x1d, 0x27, 0xd, 0xf, 0x26, 0x3003e, 0x27,
    0x25, 0x60041, 0x1d, 0x29, 0xd, 0xf, 0x28, 0x3003e, 0x29, 0x1a,
    0x100fd, 0x10038,
};

// Replace the fixture's component-wise product with two calls to a leaf that returns its second vec4 argument.
// The last call supplies the input attribute only. A stale argument or a union of all arguments adds a false bank.
static void check_calls(VkShader vs) {
    uint32_t module[sizeof vertex / 4 + 80];
    size_t used = 5;
    memcpy(module, vertex, used * 4);
    module[3] = 64;
    const uint32_t function_type[] = {0x50021, 34, 7, 7, 7}; // vec4(vec4, vec4)
    const uint32_t calls[] = {0x60039, 7, 40, 35, 0x12, 0x18,
                              0x60039, 7, 0x19, 35, 40, 0x12,
                              0x200f9, 41, 0x200f8, 41}; // unconditional branch to the next block
    for (size_t k = 5; k < sizeof vertex / 4; k += vertex[k] >> 16) {
        unsigned op = vertex[k] & 65535, n = vertex[k] >> 16;
        if (op == 54) {
            memcpy(module + used, function_type, sizeof function_type);
            used += sizeof function_type / 4;
        }
        if (op == 133) {
            memcpy(module + used, calls, sizeof calls);
            used += sizeof calls / 4;
        } else {
            memcpy(module + used, vertex + k, n * 4);
            used += n;
        }
    }
    const uint32_t leaf[] = {0x50036, 7, 35, 0, 34, 0x30037, 7, 36, 0x30037, 7, 37, 0x200f8, 38,
                             0x40053, 7, 39, 37, 0x200fe, 39, 0x10038};
    memcpy(module + used, leaf, sizeof leaf);
    vs.spv = module;
    vs.nspv = used + sizeof leaf / 4;
    VkPositionFacts facts = vk_position_inputs(&vs);
    CHECK_EQ(facts.exact.reason, POS_OK);
    CHECK_EQ(facts.exact.banks, 0);
    CHECK_EQ(facts.exact.attributes, 1);
    CHECK_EQ(facts.may.reason, POS_OK);
    CHECK_EQ(facts.may.banks, 1u << vs.bind[0].bank); // every call argument is a possible input
    CHECK_EQ(facts.may.attributes, 1);
    // The same helper with a side effect cannot be treated as a pure value.
    const uint32_t store[] = {0x3003e, 0x1c, 36, 0x200fe, 37, 0x10038};
    memcpy(module + used + 13, store, sizeof store);
    vs.nspv = used + 13 + sizeof store / 4;
    CHECK_EQ(vk_position_exact(&vs).reason, POS_CALL);
    const uint32_t recursive[] = {0x60039, 7, 39, 35, 36, 37, 0x200fe, 39, 0x10038};
    memcpy(module + used + 13, recursive, sizeof recursive);
    vs.nspv = used + 13 + sizeof recursive / 4;
    CHECK_EQ(vk_position_inputs(&vs).may.reason, POS_CALL);
}

// Position = c7[location2], through a copied access-chain pointer. The index is an input even though
// the selected element is unknown. Loading the index from untracked private storage must stay unknown.
static void check_index(void) {
    uint32_t module[] = {
        0x07230203, 0x10000, 0, 40, 0,
        0x20011, 1, 0x3000e, 0, 1, 0x7000f, 0, 20, 0x6e69616d, 0, 15, 16,
        0x40047, 15, 30, 2, 0x40047, 16, 11, 0, // input Location 2, output Position
        0x40047, 17, 33, 0, 0x40047, 17, 34, 0, 0x30047, 8, 2, // bound block
        0x50048, 8, 0, 35, 0, 0x40047, 7, 6, 16, // member offset and ArrayStride
        0x20013, 1, 0x30021, 2, 1, 0x30016, 3, 32, 0x40017, 4, 3, 4,
        0x40015, 5, 32, 0, 0x4002b, 5, 6, 4, 0x4001c, 7, 4, 6, 0x3001e, 8, 7,
        0x40020, 9, 1, 5, 0x40020, 10, 3, 4, 0x40020, 11, 2, 8, 0x40020, 12, 2, 4,
        0x40020, 13, 6, 5, 0x4002b, 5, 14, 0,
        0x4003b, 9, 15, 1, 0x4003b, 10, 16, 3, 0x4003b, 11, 17, 2, 0x5003b, 13, 18, 6, 14,
        0x50036, 1, 20, 0, 2, 0x200f8, 21,
        0x4003d, 5, 22, 15,               // index
        0x60041, 12, 23, 17, 14, 22,      // pointer to block[0][index]
        0x40053, 12, 24, 23,              // OpCopyObject
        0x4003d, 4, 25, 24, 0x3003e, 16, 25, 0x100fd, 0x10038
    };
    VkBinding bank = {.kind = VKB_UNIFORM_BANK, .binding = 0, .bank = 7};
    VkShader vs = {.spv = module, .nspv = sizeof module / 4, .bind = &bank, .nbind = 1};
    VkPositionInputs p = vk_position_exact(&vs);
    CHECK_EQ(p.reason, POS_OK);
    CHECK_EQ(p.banks, 1u << 7);
    CHECK_EQ(p.attributes, 1u << 2);
    for (size_t k = 5; k < vs.nspv; k += module[k] >> 16)
        if (module[k] == 0x4003d && module[k + 2] == 22) module[k + 3] = 18;
    CHECK_EQ(vk_position_exact(&vs).reason, POS_INDEX);
}

// Insert control flow after the fixture's Position store. A conditional path could overwrite Position.
static void check_flow(VkShader vs) {
    uint32_t module[sizeof vertex / 4 + 32];
    size_t tail = sizeof vertex / 4 - 2; // replace Return and FunctionEnd
    memcpy(module, vertex, tail * 4);
    module[3] = 48;
    vs.spv = module;
    const uint32_t loop[] = {0x200f9, 34, 0x200f8, 34, 0x400f6, 36, 35, 0, 0x200f9, 35,
                             0x200f8, 35, 0x200f9, 34, 0x200f8, 36, 0x100fd, 0x10038};
    memcpy(module + tail, loop, sizeof loop);
    vs.nspv = tail + sizeof loop / 4;
    CHECK_EQ(vk_position_exact(&vs).reason, POS_LOOP);
    const uint32_t jump[] = {0x200f9, 35, 0x200f8, 34, 0x100fd, 0x200f8, 35, 0x100fd, 0x10038};
    memcpy(module + tail, jump, sizeof jump);
    vs.nspv = tail + sizeof jump / 4;
    CHECK_EQ(vk_position_exact(&vs).reason, POS_BRANCH);
    const uint32_t phi[] = {0x200f9, 34, 0x200f8, 34, 0x500f5, 7, 35, 0x19, 5,
                            0x3003e, 0x1b, 35, 0x100fd, 0x10038};
    memcpy(module + tail, phi, sizeof phi);
    vs.nspv = tail + sizeof phi / 4;
    VkPositionInputs forwarded = vk_position_exact(&vs);
    CHECK_EQ(forwarded.reason, POS_OK);
    CHECK_EQ(forwarded.banks, 1u << vs.bind[0].bank);
    CHECK_EQ(forwarded.attributes, 1);
    const uint32_t loop_phi[] = {0x200f9, 34, 0x200f8, 34, 0x700f5, 7, 37, 0x19, 5, 0x12, 35,
                                 0x400f6, 36, 35, 0, 0x200f9, 35, 0x200f8, 35, 0x200f9, 34,
                                 0x200f8, 36, 0x100fd, 0x10038};
    memcpy(module + tail, loop_phi, sizeof loop_phi);
    vs.nspv = tail + sizeof loop_phi / 4;
    CHECK_EQ(vk_position_exact(&vs).reason, POS_PHI);
}

// The four array banks contain vec4s at offset 16. A separate row-major block exercises noncontiguous loads.
typedef struct {
    uint32_t words[640];
    unsigned used;
} Program;
static void emit(Program *p, const uint32_t *words, unsigned n) {
    if (n > sizeof p->words / sizeof *p->words - p->used) {
        CHECK(0);
        return;
    }
    p->words[p->used++] = n << 16 | words[0];
    memcpy(p->words + p->used, words + 1, (n - 1) * sizeof *words);
    p->used += n - 1;
}
#define INST(p, ...) emit(p, (uint32_t[]){__VA_ARGS__}, sizeof((uint32_t[]){__VA_ARGS__}) / sizeof(uint32_t))
enum {
    idVoid = 1, idF32, idU32, idV4, idBool, idZero, idOne, idThree, idFour, idArray, idBlock, idUbo, idUboVec,
    idInput, idOutput, idLocal, idPrivatePtr, idVoidFn, idVecFn, idPtrFn, idPosition, idVarying, idIndex, idBank5,
    idBank7, idBank9, idBank13, idMatrix, idMatrixBlock, idMatrixPtr, idPalette, idImage, idImagePtr, idTexture,
    idU2, idCoord, idState, idMain, idMainLabel, idHelper, idEntry, idLeft, idRight, idMerge, idCond, idAPtr, idA,
    idBPtr, idB, idCPtr, idC, idVPtr, idV, idIndexValue, idTemp, idNext, idSum, idResult, idBody, idContinue,
    idSkinPtr, idSkin, idComp, idImageValue, idArg, idAlt, idIteration, idIncremented, idRow, idRowIndex,
    idTwo, idLocalF, idOutF, idVoidPtrFn, idVec0, idNullV4, idOneF, idUnitV4, idWriter, idReader, idX0, idX1, idX2, idX3, idX4,
    idX5, idX6, idX7, idX8, idEndId
};
static Program fixture(void) {
    Program p = {{0x07230203, 0x10300, 0, idEndId, 0}, 5};
    INST(&p, 17, 1);  // Shader
    INST(&p, 17, 61); // GroupNonUniform
    INST(&p, 17, 64); // GroupNonUniformBallot
    INST(&p, 14, 0, 1);
    INST(&p, 15, 0, idMain, 0x6e69616d, 0, idPosition, idVarying, idIndex);
    INST(&p, 71, idPosition, 11, 0);
    INST(&p, 71, idVarying, 30, 0);
    INST(&p, 71, idIndex, 30, 2);
    INST(&p, 71, idArray, 6, 16);
    INST(&p, 71, idBlock, 2);
    INST(&p, 72, idBlock, 0, 35, 16);
    for (unsigned v = idBank5; v <= idBank13; v++) {
        INST(&p, 71, v, 33, v - idBank5);
        INST(&p, 71, v, 34, 0);
    }
    INST(&p, 71, idMatrixBlock, 2);
    INST(&p, 72, idMatrixBlock, 0, 35, 32);
    INST(&p, 72, idMatrixBlock, 0, 7, 16);
    INST(&p, 72, idMatrixBlock, 0, 4); // RowMajor
    INST(&p, 71, idPalette, 33, 4);
    INST(&p, 71, idPalette, 34, 0);
    INST(&p, 71, idTexture, 33, 40);
    INST(&p, 71, idTexture, 34, 0);
    INST(&p, 19, idVoid);
    INST(&p, 20, idBool);
    INST(&p, 22, idF32, 32);
    INST(&p, 21, idU32, 32, 0);
    INST(&p, 23, idV4, idF32, 4);
    INST(&p, 23, idU2, idU32, 2);
    INST(&p, 43, idU32, idZero, 0);
    INST(&p, 43, idU32, idOne, 1);
    INST(&p, 43, idU32, idTwo, 2);
    INST(&p, 43, idU32, idThree, 3);
    INST(&p, 43, idU32, idFour, 4);
    INST(&p, 44, idU2, idCoord, idZero, idZero);
    INST(&p, 28, idArray, idV4, idFour);
    INST(&p, 30, idBlock, idArray);
    INST(&p, 32, idUbo, 2, idBlock);
    INST(&p, 32, idUboVec, 2, idV4);
    INST(&p, 32, idInput, 1, idU32);
    INST(&p, 32, idOutput, 3, idV4);
    INST(&p, 32, idLocal, 7, idV4);
    INST(&p, 32, idPrivatePtr, 6, idV4);
    INST(&p, 33, idVoidFn, idVoid);
    INST(&p, 33, idVecFn, idV4, idV4);
    INST(&p, 33, idPtrFn, idV4, idLocal);
    INST(&p, 32, idLocalF, 7, idF32);
    INST(&p, 32, idOutF, 3, idF32);
    INST(&p, 33, idVoidPtrFn, idVoid, idLocal, idV4);
    INST(&p, 33, idX8, idVoid, idOutput); // void(Output vec4 pointer)
    INST(&p, 33, idVec0, idV4);
    INST(&p, 46, idV4, idNullV4);
    INST(&p, 43, idF32, idOneF, 0x3f800000);
    INST(&p, 44, idV4, idUnitV4, idOneF, idOneF, idOneF, idOneF);
    INST(&p, 25, idImage, idF32, 1, 0, 0, 0, 1, 0); // texture2D
    INST(&p, 24, idMatrix, idV4, 3);
    INST(&p, 30, idMatrixBlock, idMatrix);
    INST(&p, 32, idMatrixPtr, 2, idMatrixBlock);
    INST(&p, 59, idMatrixPtr, idPalette, 2);
    INST(&p, 32, idImagePtr, 0, idImage);
    INST(&p, 59, idImagePtr, idTexture, 0);
    INST(&p, 59, idPrivatePtr, idState, 6);
    INST(&p, 59, idInput, idIndex, 1);
    INST(&p, 59, idOutput, idPosition, 3);
    INST(&p, 59, idOutput, idVarying, 3);
    for (unsigned v = idBank5; v <= idBank13; v++) INST(&p, 59, idUbo, v, 2);
    INST(&p, 54, idVoid, idMain, 0, idVoidFn);
    INST(&p, 248, idMainLabel);
    return p;
}
static void read_bank(Program *p, unsigned bank, unsigned index, unsigned ptr, unsigned result) {
    INST(p, 65, idUboVec, ptr, bank, idZero, index);
    INST(p, 61, idV4, result, ptr);
}
static void control_word(Program *p) {
    read_bank(p, idBank9, idZero, idCPtr, idC);
    INST(p, 81, idF32, idComp, idC, 0);
    INST(p, 124, idU32, idTemp, idComp);
}
static void varying(Program *p) {
    read_bank(p, idBank13, idThree, idVPtr, idV);
    INST(p, 62, idVarying, idV);
}
static void choose(Program *p, int helper) {
    control_word(p);
    INST(p, 171, idBool, idCond, idTemp, idZero);
    INST(p, 247, idMerge, 0);
    if (helper)
        INST(p, 251, idTemp, idRight, 1, idLeft); // OpSwitch in the callee
    else
        INST(p, 250, idCond, idLeft, idRight);
    INST(p, 248, idLeft);
    read_bank(p, idBank5, idOne, idAPtr, idA);
    INST(p, 249, idMerge);
    INST(p, 248, idRight);
    read_bank(p, idBank7, idThree, idBPtr, idB);
    INST(p, 249, idMerge);
    INST(p, 248, idMerge);
    INST(p, 245, idV4, idResult, idA, idLeft, idB, idRight);
    if (helper)
        INST(p, 254, idResult);
    else
        INST(p, 62, idPosition, idResult);
}
static VkShader fixture_shader(Program *p) {
    static VkBinding bindings[] = {
        {.binding = 0, .kind = VKB_UNIFORM_BANK, .bank = 5},  {.binding = 1, .kind = VKB_UNIFORM_BANK, .bank = 7},
        {.binding = 2, .kind = VKB_UNIFORM_BANK, .bank = 9},  {.binding = 3, .kind = VKB_UNIFORM_BANK, .bank = 13},
        {.binding = 4, .kind = VKB_UNIFORM_BANK, .bank = 10}, {.binding = 40, .kind = VKB_TEXTURE}};
    return (VkShader){.spv = p->words, .nspv = p->used, .nbind = sizeof bindings / sizeof *bindings, .bind = bindings};
}
static VkPositionFacts analyse(Program *p) {
    VkShader vs = fixture_shader(p);
    // Every program of the soundness attacks is also offered to the previous-position rewrite: it must come back
    // proven (its own analysis agrees on the output) or refused with a reason, never wrong.
    st_previous_any(vs);
    return vk_position_inputs(&vs);
}
static void branches(void) {
    for (int helper = 0; helper < 2; helper++) {
        Program p = fixture();
        varying(&p);
        if (helper) {
            INST(&p, 57, idV4, idNext, idHelper, idV);
            INST(&p, 62, idPosition, idNext);
            INST(&p, 253);
            INST(&p, 56);
            INST(&p, 54, idV4, idHelper, 0, idVecFn);
            INST(&p, 55, idV4, idArg);
            INST(&p, 248, idEntry);
        }
        choose(&p, helper);
        if (!helper) INST(&p, 253);
        INST(&p, 56);
        VkPositionFacts facts = analyse(&p);
        st_previous(fixture_shader(&p), 0);
        CHECK_EQ(facts.may.reason, POS_OK);
        // The helper also takes the varying as an unused argument (conservative call rule).
        CHECK_EQ(facts.may.banks, 0x2a0u | (helper ? 1u << 13 : 0));
        CHECK_EQ(facts.first[5], 32);
        CHECK_EQ(facts.end[5], 48);
        CHECK_EQ(facts.first[7], 64);
        CHECK_EQ(facts.end[7], 80);
        CHECK_EQ(facts.whole, 0);
        CHECK(facts.exact.reason != POS_OK);
    }
}
// All three banks participate in an if/else for a varying. Execution always rejoins before the Position store.
static void varying_branch(void) {
    Program p = fixture();
    choose(&p, 0);
    p.words[p.used - 2] = idVarying;
    INST(&p, 61, idU32, idIndexValue, idIndex);
    read_bank(&p, idBank13, idIndexValue, idVPtr, idV);
    INST(&p, 62, idPosition, idV);
    INST(&p, 253);
    INST(&p, 56);
    VkPositionFacts facts = analyse(&p);
    CHECK_EQ(facts.may.reason, POS_OK);
    CHECK_EQ(facts.may.banks, 1u << 13);
    CHECK_EQ(facts.may.attributes, 4);
    st_previous(fixture_shader(&p), 0);
}

static void previous_camera(void) {
    Program p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    INST(&p, 129, idV4, idResult, idA, idB);
    INST(&p, 62, idPosition, idResult);
    INST(&p, 253);
    INST(&p, 56);
    st_previous(fixture_shader(&p), 1u << 5);

    // Capture the other varying through Xfb. The new Location must receive no capture decorations.
    Program xfb = p;
    xfb.used = 5;
    for (unsigned k = 5; k < p.used; k += p.words[k] >> 16) {
        unsigned op = p.words[k] & 65535, n = p.words[k] >> 16;
        if (op == 14) INST(&xfb, 17, 53); // TransformFeedback
        if (op == 19) {
            INST(&xfb, 71, idPosition, 18); // Invariant
            INST(&xfb, 71, idResult, 42); // NoContraction
            INST(&xfb, 71, idVarying, 36, 0);
            INST(&xfb, 71, idVarying, 37, 16);
            INST(&xfb, 71, idVarying, 35, 0);
        }
        if (op == 253) INST(&xfb, 62, idVarying, idA);
        memcpy(xfb.words + xfb.used, p.words + k, n * sizeof *p.words);
        xfb.used += n;
        if (op == 15) INST(&xfb, 16, idMain, 11); // Xfb
    }
    st_previous(fixture_shader(&xfb), 1u << 5);
}

// Two descriptor types expose one NVN bank. Both must reference the previous bytes at their own bindings.
static void previous_bank_views(void) {
    Program template = fixture(), p = template;
    p.used = 5;
    for (unsigned k = 5; k < template.used; k += template.words[k] >> 16) {
        const uint32_t *i = template.words + k;
        unsigned n = i[0] >> 16;
        if ((i[0] & 65535) == 59 && i[2] == idBank7) {
            INST(&p, 32, idX0, 12, idBlock);
            INST(&p, 32, idX1, 12, idV4);
            INST(&p, 59, idX0, idBank7, 12);
        } else {
            memcpy(p.words + p.used, i, n * sizeof *i);
            p.used += n;
        }
    }
    read_bank(&p, idBank5, idZero, idAPtr, idA);
    INST(&p, 65, idX1, idBPtr, idBank7, idZero, idOne);
    INST(&p, 61, idV4, idB, idBPtr);
    INST(&p, 129, idV4, idResult, idA, idB);
    INST(&p, 62, idPosition, idResult);
    INST(&p, 253);
    INST(&p, 56);
    VkBinding views[] = {{.kind = VKB_UNIFORM_BANK, .bank = 5}, {.kind = VKB_BANK_WORDS, .binding = 1, .bank = 5}};
    VkShader shader = {.spv = p.words, .nspv = p.used, .bind = views, .nbind = 2};
    st_previous(shader, 0);
    VkPositionFacts f = vk_position_inputs(&shader);
    VkPreviousBinding one = {.bank = 5, .binding = 16};
    VkPreviousModule v = vk_spirv_previous(&shader, &f, 0, &one, 1, 12);
    CHECK(!v.words && v.reason && !strcmp(v.reason, "missing previous binding"));
    free(v.words);
}

static void previous_memory_refusals(void) {
    const char *const reasons[] = {"read of another output", "unrelated bank needed by cloned control or memory",
                                   "memory access operands", "unsupported cloned instruction"};
    for (unsigned j = 0; j < sizeof reasons / sizeof *reasons; j++) {
        Program p = fixture();
        read_bank(&p, idBank5, idZero, idAPtr, idA);
        if (j == 0) {
            INST(&p, 62, idVarying, idA);
            INST(&p, 61, idV4, idB, idVarying);
            INST(&p, 62, idPosition, idB);
        } else {
            if (j == 1) {
                read_bank(&p, idBank7, idOne, idBPtr, idB);
                INST(&p, 62, idState, idB);
            } else if (j == 2) {
                INST(&p, 61, idV4, idB, idAPtr, 2, 16); // Aligned 16
            } else {
                INST(&p, 61, idU32, idIndexValue, idIndex);
                INST(&p, 338, idU32, idResult, idThree, idIndexValue);
                INST(&p, 112, idF32, idComp, idResult);
                INST(&p, 80, idV4, idB, idComp, idComp, idComp, idComp);
                INST(&p, 62, idState, idB);
            }
            INST(&p, 62, idPosition, idA);
        }
        INST(&p, 253);
        INST(&p, 56);
        VkShader s = fixture_shader(&p);
        VkPositionFacts f = vk_position_inputs(&s);
        CHECK_EQ(f.may.reason, POS_OK);
        VkPreviousModule v = vk_spirv_previous(&s, &f, f.may.banks, NULL, 0, 12);
        CHECK(!v.words && v.reason && !strcmp(v.reason, reasons[j]));
        free(v.words);
    }
}

// ---- Attacks on the previous-position rewrite itself ----
#define W(n, op) ((uint32_t)(n) << 16 | (op))
static void splice(Program *p, unsigned at, unsigned remove, const uint32_t *words, unsigned n) {
    if (p->used - remove + n > sizeof p->words / sizeof *p->words) {
        CHECK(0);
        return;
    }
    memmove(p->words + at + n, p->words + at + remove, (p->used - at - remove) * sizeof *words);
    memcpy(p->words + at, words, n * sizeof *words);
    p->used = p->used - remove + n;
}
static unsigned find_op(const Program *p, unsigned op, unsigned id) {
    for (unsigned k = 5; k < p->used; k += p->words[k] >> 16)
        if ((p->words[k] & 65535) == op && (!id || p->words[k + 1] == id || p->words[k + 2] == id)) return k;
    CHECK(0);
    return 0;
}
static void refuse_with(Program *p, uint32_t shared, const char *reason) {
    VkShader vs = fixture_shader(p);
    VkPositionReason analysis;
    VkPreviousModule v = st_previous_try(vs, shared, &analysis);
    CHECK_EQ(analysis, POS_OK);
    CHECK(!v.words && v.reason && !strcmp(v.reason, reason));
    if (v.reason && strcmp(v.reason, reason)) printf("  got refusal '%s', wanted '%s'\n", v.reason, reason);
    free(v.words);
}
// Count the stores the cloned section makes into the new Location 12 variable.
static unsigned stores_to_new_output(const VkPreviousModule *v) {
    uint32_t out = 0;
    for (size_t k = 5; k < v->count; k += v->words[k] >> 16)
        if ((v->words[k] & 65535) == 71 && v->words[k + 2] == 30 && v->words[k + 3] == 12) out = v->words[k + 1];
    unsigned n = 0;
    for (size_t k = 5; k < v->count; k += v->words[k] >> 16)
        n += (v->words[k] & 65535) == 62 && v->words[k + 1] == out;
    return n;
}
static void finish(Program *p) {
    INST(p, 253);
    INST(p, 56);
}

static void previous_attacks(void) {
    // A callee writes Position through a pointer parameter. The pointer cannot be redirected: refuse.
    Program p = fixture();
    INST(&p, 57, idVoid, idX0, idHelper, idPosition);
    finish(&p);
    INST(&p, 54, idVoid, idHelper, 0, idX8);
    INST(&p, 55, idOutput, idX1);
    INST(&p, 248, idEntry);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idX1, idA);
    finish(&p);
    refuse_with(&p, 0, "unsupported Position pointer");

    // Position written twice: both stores stay, in order (the last write wins in the clone as in the original).
    p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    INST(&p, 62, idPosition, idA);
    INST(&p, 62, idPosition, idB);
    finish(&p);
    st_previous(fixture_shader(&p), 0);
    VkPositionReason analysis;
    VkPreviousModule v = st_previous_try(fixture_shader(&p), 0, &analysis);
    CHECK(v.words != NULL);
    if (v.words) {
        CHECK_EQ(stores_to_new_output(&v), 2);
    }
    free(v.words);

    // A Private global with an initializer, changed on one path before Position: the clone gets its own copy with
    // the same initializer, and the original's variable is never written by the clone (checked by the structure test).
    p = fixture();
    unsigned at = find_op(&p, 59, idState);
    const uint32_t init[] = {W(5, 59), idPrivatePtr, idState, 6, idUnitV4};
    splice(&p, at, 4, init, 5);
    control_word(&p);
    INST(&p, 171, idBool, idCond, idTemp, idZero);
    INST(&p, 247, idMerge, 0);
    INST(&p, 250, idCond, idLeft, idMerge);
    INST(&p, 248, idLeft);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idState, idA);
    INST(&p, 249, idMerge);
    INST(&p, 248, idMerge);
    INST(&p, 61, idV4, idX0, idState);
    INST(&p, 62, idPosition, idX0);
    finish(&p);
    st_previous(fixture_shader(&p), 0);
    v = st_previous_try(fixture_shader(&p), 0, &analysis);
    unsigned initialised = 0;
    for (size_t k = 5; v.words && k < v.count; k += v.words[k] >> 16)
        initialised += (v.words[k] & 65535) == 59 && v.words[k] >> 16 == 5 && v.words[k + 4] == idUnitV4;
    CHECK_EQ(initialised, 2);
    free(v.words);

    // One bank read both whole (a struct load) and through a runtime index: one previous view serves both.
    p = fixture();
    INST(&p, 61, idBlock, idX0, idBank5);
    INST(&p, 81, idV4, idA, idX0, 0, 1);
    INST(&p, 61, idU32, idIndexValue, idIndex);
    read_bank(&p, idBank5, idIndexValue, idAPtr, idB);
    INST(&p, 129, idV4, idResult, idA, idB);
    INST(&p, 62, idPosition, idResult);
    finish(&p);
    st_previous(fixture_shader(&p), 0);

    // Two entry points in one module cannot name one wrapper.
    p = fixture();
    p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idPosition, idA);
    finish(&p);
    INST(&p, 54, idVoid, idHelper, 0, idVoidFn);
    INST(&p, 248, idEntry);
    finish(&p);
    const uint32_t second[] = {W(6, 15), 0, idHelper, 0x6e69616d, 0, idPosition};
    unsigned first_entry = find_op(&p, 15, 0);
    splice(&p, first_entry + (p.words[first_entry] >> 16), 0, second, 6);
    VkPreviousModule two = st_previous_try(fixture_shader(&p), 0, &analysis);
    CHECK(!two.words && two.reason);
    free(two.words);

    // Execution modes other than Xfb change what the wrapper must declare: refused.
    p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idPosition, idA);
    finish(&p);
    const uint32_t mode[] = {W(4, 16), idMain, 4461, 32}; // SignedZeroInfNanPreserve
    first_entry = find_op(&p, 15, 0);
    splice(&p, first_entry + (p.words[first_entry] >> 16), 0, mode, 4);
    refuse_with(&p, 0, "unsupported module semantics");

    // A table row on the descriptor of a non-bank resource, or on another bank's binding, collides.
    p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idPosition, idA);
    finish(&p);
    VkShader vs = fixture_shader(&p);
    VkPositionFacts f = vk_position_inputs(&vs);
    VkPreviousBinding row = {.bank = 5, .source_binding = 0, .set = 0, .binding = 40};
    v = vk_spirv_previous(&vs, &f, 0, &row, 1, 12);
    CHECK(!v.words && v.reason && !strcmp(v.reason, "descriptor collision"));
    row.binding = 1; // bank 7's binding
    v = vk_spirv_previous(&vs, &f, 0, &row, 1, 12);
    CHECK(!v.words && v.reason && !strcmp(v.reason, "descriptor collision"));
    row.binding = 4; // bank 10's binding (not read by the position, but declared in the module)
    v = vk_spirv_previous(&vs, &f, 0, &row, 1, 12);
    CHECK(!v.words && v.reason && !strcmp(v.reason, "descriptor collision"));

    // A specialization constant in the position arithmetic is outside the analysis (the value is chosen at pipeline
    // creation), so the rewrite is refused through the analysis' own verdict.
    p = fixture();
    const uint32_t spec_decoration[] = {W(4, 71), idX6, 1, 7};
    splice(&p, find_op(&p, 71, 0), 0, spec_decoration, 4);
    const uint32_t spec[] = {W(4, 50), idF32, idX6, 0x3f800000};
    splice(&p, find_op(&p, 54, 0), 0, spec, 4);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 142, idV4, idResult, idA, idX6);
    INST(&p, 62, idPosition, idResult);
    finish(&p);
    v = st_previous_try(fixture_shader(&p), 0, &analysis);
    CHECK(!v.words && v.reason);
    if (analysis == POS_OK) printf("analysis accepted a specialization constant: %s\n", v.reason);
    free(v.words);

    // A bank value carried through two helper levels by a pointer parameter into the caller's local (the analysis'
    // Function-pointer scope covers the whole caller stack, not only the direct caller).
    p = fixture();
    INST(&p, 59, idLocal, idX0, 7); // variables first: the validator wants them at the head of the block
    varying(&p);
    INST(&p, 62, idX0, idNullV4);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    INST(&p, 57, idVoid, idX1, idHelper, idX0, idB);
    INST(&p, 61, idV4, idX2, idX0);
    INST(&p, 62, idPosition, idX2);
    finish(&p);
    INST(&p, 54, idVoid, idHelper, 0, idVoidPtrFn);
    INST(&p, 55, idLocal, idX3);
    INST(&p, 55, idV4, idX4);
    INST(&p, 248, idEntry);
    INST(&p, 57, idVoid, idX5, idWriter, idX3, idX4);
    finish(&p);
    INST(&p, 54, idVoid, idWriter, 0, idVoidPtrFn);
    INST(&p, 55, idLocal, idX6);
    INST(&p, 55, idV4, idX7);
    INST(&p, 248, idRight);
    INST(&p, 62, idX6, idX7);
    finish(&p);
    CHECK_EQ(analyse(&p).may.banks, 1u << 7);
    st_previous(fixture_shader(&p), 0);

    // SPIR-V 1.4 lists every global in the entry interface: the wrapper must list the clones too.
    p = fixture();
    p.words[1] = 0x10400;
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 61, idV4, idB, idState);
    INST(&p, 129, idV4, idResult, idA, idB);
    INST(&p, 62, idState, idResult);
    INST(&p, 62, idPosition, idResult);
    finish(&p);
    const uint32_t entry[] = {W(10, 15), 0, idMain, 0x6e69616d, 0, idPosition, idVarying, idIndex, idBank5, idState};
    at = find_op(&p, 15, 0);
    splice(&p, at, p.words[at] >> 16, entry, 10);
    st_previous(fixture_shader(&p), 0);
    v = st_previous_try(fixture_shader(&p), 0, &analysis);
    CHECK(v.words != NULL);
    if (v.words) {
        unsigned in_list = 0, globals = 0;
        for (size_t k = 5; k < v.count; k += v.words[k] >> 16) {
            if ((v.words[k] & 65535) == 59 && v.words[k + 3] != 7 && v.words[k + 2] >= idEndId) {
                globals++;
                for (size_t j = 5; j < v.count; j += v.words[j] >> 16)
                    if ((v.words[j] & 65535) == 15)
                        for (unsigned n = 5; n < (v.words[j] >> 16); n++) in_list += v.words[j + n] == v.words[k + 2];
            }
        }
        CHECK_EQ(globals, 3); // the previous bank view, the Private copy and the new output
        CHECK_EQ(in_list, globals);
    }
    free(v.words);
}
// Writes into the other members of gl_PerVertex (PointSize here) must never reach the clone, by a store or by a copy.
static void previous_other_members(void) {
    uint32_t module[sizeof fullscreen / 4 + 16];
    size_t tail = sizeof fullscreen / 4 - 2; // before Return and FunctionEnd
    memcpy(module, fullscreen, tail * 4);
    module[3] = 0x2d;
    const uint32_t point_size[] = {W(5, 65), 0x1d, 0x2a, 0xd, 0x13, W(3, 62), 0x2a, 0x25};
    memcpy(module + tail, point_size, sizeof point_size);
    size_t used = tail + sizeof point_size / 4;
    module[used] = fullscreen[tail];
    module[used + 1] = fullscreen[tail + 1];
    VkShader vs = {.spv = module, .nspv = used + 2};
    st_previous(vs, 0);
    VkPositionReason analysis;
    VkPreviousModule v = st_previous_try(vs, 0, &analysis);
    CHECK(v.words != NULL);
    free(v.words);

    // A copy of memory from Position.z into PointSize and a read of PointSize into Position.x are both refused.
    const uint32_t copy[] = {W(3, 63), 0x2a, 0x27};
    memcpy(module + used, copy, sizeof copy);
    used += 3;
    module[used] = fullscreen[tail];
    module[used + 1] = fullscreen[tail + 1];
    vs.nspv = used + 2;
    v = st_previous_try(vs, 0, &analysis);
    // The analysis already gives up on OpCopyMemory (POS_MEMORY); the rewrite's own check is the second line.
    CHECK(!v.words && v.reason);
    free(v.words);
    used -= 3;
    const uint32_t read[] = {W(4, 61), 0x6, 0x2b, 0x2a, W(3, 62), 0x27, 0x2b};
    memcpy(module + used, read, sizeof read);
    used += 7;
    module[used] = fullscreen[tail];
    module[used + 1] = fullscreen[tail + 1];
    module[3] = 0x2d;
    vs.nspv = used + 2;
    v = st_previous_try(vs, 0, &analysis);
    CHECK_EQ(analysis, POS_OK);
    CHECK(!v.words && v.reason && !strcmp(v.reason, "read of another output"));
    free(v.words);
}
static void skin_loop(void) {
    Program p = fixture();
    read_bank(&p, idBank5, idZero, idAPtr, idA);
    INST(&p, 61, idU32, idIndexValue, idIndex);
    INST(&p, 249, idEntry);
    INST(&p, 248, idEntry);
    INST(&p, 245, idV4, idSum, idA, idMainLabel, idNext, idContinue);
    INST(&p, 245, idU32, idIteration, idZero, idMainLabel, idIncremented, idContinue);
    control_word(&p);
    INST(&p, 176, idBool, idCond, idIteration, idTemp); // iterate over the palette rows

    INST(&p, 246, idMerge, idContinue, 0);
    INST(&p, 250, idCond, idBody, idMerge);
    INST(&p, 248, idBody);
    INST(&p, 128, idU32, idRow, idIteration, idIndexValue);
    INST(&p, 199, idU32, idRowIndex, idRow, idThree);
    read_bank(&p, idBank7, idRowIndex, idSkinPtr, idSkin);
    INST(&p, 129, idV4, idNext, idSum, idSkin);
    INST(&p, 249, idContinue);
    INST(&p, 248, idContinue);
    INST(&p, 128, idU32, idIncremented, idIteration, idOne);
    INST(&p, 249, idEntry);
    INST(&p, 248, idMerge);
    INST(&p, 62, idPosition, idSum);
    INST(&p, 253);
    INST(&p, 56);
    VkPositionFacts facts = analyse(&p);
    CHECK_EQ(facts.may.reason, POS_OK);
    CHECK_EQ(facts.may.banks, 0x2a0);
    CHECK_EQ(facts.may.attributes, 4);
    CHECK_EQ(facts.whole, 1u << 7);
    st_previous(fixture_shader(&p), 0);
}
// A pointer formal may refer to either caller variable. Both variables' stores participate in the summary.
static void pointer_argument(void) {
    Program p = fixture();
    INST(&p, 59, idLocal, idTemp, 7);
    INST(&p, 59, idLocal, idAlt, 7);
    read_bank(&p, idBank5, idZero, idAPtr, idA);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    INST(&p, 62, idTemp, idA);
    INST(&p, 62, idAlt, idB);
    INST(&p, 57, idV4, idNext, idHelper, idTemp);
    INST(&p, 57, idV4, idResult, idHelper, idAlt);
    INST(&p, 62, idPosition, idResult);
    INST(&p, 253);
    INST(&p, 56);
    INST(&p, 54, idV4, idHelper, 0, idPtrFn);
    INST(&p, 55, idLocal, idArg);
    INST(&p, 248, idEntry);
    INST(&p, 61, idV4, idSum, idArg);
    INST(&p, 254, idSum);
    INST(&p, 56);
    VkPositionFacts facts = analyse(&p);
    CHECK_EQ(facts.may.reason, POS_OK);
    CHECK_EQ(facts.may.banks, 0xa0u);
    st_previous(fixture_shader(&p), 1u << 5); // camera stays current, object bank comes from the previous draw
}
static void matrix_column(void) {
    Program p = fixture();
    read_bank(&p, idPalette, idOne, idAPtr, idA);
    INST(&p, 62, idPosition, idA);
    INST(&p, 253);
    INST(&p, 56);
    VkPositionFacts facts = analyse(&p);
    CHECK_EQ(facts.may.reason, POS_OK);
    CHECK_EQ(facts.may.banks, 1u << 10);
    CHECK_EQ(facts.whole, 0);
    CHECK_EQ(facts.first[10], 36);
    CHECK_EQ(facts.end[10], 88); // four scalar reads at byte 36, 52, 68 and 84
    st_previous(fixture_shader(&p), 0);
}
static void memory_and_resource(void) {
    Program p = fixture();
    INST(&p, 59, idLocal, idTemp, 7);
    read_bank(&p, idBank5, idThree, idAPtr, idA);
    INST(&p, 62, idTemp, idA);
    INST(&p, 61, idV4, idResult, idTemp);
    INST(&p, 62, idState, idResult);
    INST(&p, 61, idV4, idNext, idState);
    INST(&p, 62, idPosition, idNext);
    varying(&p);
    INST(&p, 253);
    INST(&p, 56);
    VkPositionFacts facts = analyse(&p);
    CHECK_EQ(facts.may.reason, POS_OK);
    CHECK_EQ(facts.may.banks, 1u << 5);
    CHECK_EQ(facts.first[5], 64);
    CHECK_EQ(facts.end[5], 80);
    CHECK_EQ(facts.exact.reason, POS_MEMORY);
    st_previous(fixture_shader(&p), 0);

    p = fixture();
    INST(&p, 61, idImage, idImageValue, idTexture);
    INST(&p, 95, idV4, idResult, idImageValue, idCoord, 2, idZero); // OpImageFetch with Lod 0
    INST(&p, 62, idPosition, idResult);
    INST(&p, 253);
    INST(&p, 56);
    facts = analyse(&p);
    CHECK_EQ(facts.may.reason, POS_OK);
    CHECK_EQ(facts.may.banks, 0);
    CHECK(facts.resources == (UINT64_C(1) << 40));
    st_previous(fixture_shader(&p), 0);
    CHECK(facts.exact.reason != POS_OK);

    p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 61, idU32, idIndexValue, idIndex);
    INST(&p, 338, idU32, idResult, idThree, idIndexValue); // subgroup broadcast: source lane unmodelled
    read_bank(&p, idBank7, idResult, idSkinPtr, idSkin);
    INST(&p, 62, idPosition, idSkin);
    INST(&p, 253);
    INST(&p, 56);
    CHECK_EQ(analyse(&p).may.reason, POS_UNSUPPORTED);
    p.words[p.used - 3] = idA; // the unsupported value now only feeds an unused load
    CHECK_EQ(analyse(&p).may.reason, POS_OK);
    p.used--;
    CHECK_EQ(analyse(&p).may.reason, POS_MODULE);
}
// Soundness attacks. Each program hides a bank behind a different way of carrying a value to Position; the
// analysis must either name the bank or give up with a reason. The decoy bank (13) is only ever read into a varying.
static void must_have(Program *p, uint32_t banks) {
    INST(p, 253);
    INST(p, 56);
    VkPositionFacts f = analyse(p);
    CHECK_EQ(f.may.reason, POS_OK);
    CHECK_EQ(f.may.banks & banks, banks);
    CHECK_EQ(f.may.banks & (1u << 13), 0);
}
static void finish_function(Program *p) {
    INST(p, 253);
    INST(p, 56);
}
static void attack_memory_shapes(void) {
    // A component stored through an access chain into a Function vector, then the vector loaded whole.
    Program p = fixture();
    varying(&p);
    INST(&p, 59, idLocal, idX0, 7);
    INST(&p, 62, idX0, idNullV4);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 81, idF32, idX1, idA, 0);
    INST(&p, 65, idLocalF, idX2, idX0, idThree);
    INST(&p, 62, idX2, idX1);
    INST(&p, 61, idV4, idX3, idX0);
    INST(&p, 62, idPosition, idX3);
    must_have(&p, 1u << 5);

    // A value copied through the Output varying and read back.
    p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idVarying, idA);
    INST(&p, 61, idV4, idX0, idVarying);
    INST(&p, 62, idPosition, idX0);
    must_have(&p, 1u << 5);

    // OpCopyMemory moves a bank value between two Function variables: give up or keep the bank.
    p = fixture();
    INST(&p, 59, idLocal, idX0, 7);
    INST(&p, 59, idLocal, idX1, 7);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idX0, idA);
    INST(&p, 63, idX1, idX0);
    INST(&p, 61, idV4, idX2, idX1);
    INST(&p, 62, idPosition, idX2);
    finish_function(&p);
    VkPositionFacts f = analyse(&p);
    CHECK(f.may.reason != POS_OK || (f.may.banks & (1u << 5)));

    // A store through a pointer chosen by a condition: the data and the selector both reach Position.
    p = fixture();
    INST(&p, 59, idLocal, idX0, 7);
    INST(&p, 59, idLocal, idX1, 7);
    INST(&p, 62, idX0, idNullV4);
    INST(&p, 62, idX1, idNullV4);
    control_word(&p);
    INST(&p, 171, idBool, idCond, idTemp, idZero);
    INST(&p, 169, idLocal, idX2, idCond, idX0, idX1);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idX2, idA);
    INST(&p, 61, idV4, idX3, idX1);
    INST(&p, 62, idPosition, idX3);
    must_have(&p, 1u << 5 | 1u << 9);
}
static void attack_composites(void) {
    // OpSelect, OpVectorShuffle, OpCompositeInsert and OpCompositeExtract each carry an operand to the result.
    Program p = fixture();
    varying(&p);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    control_word(&p);
    INST(&p, 171, idBool, idCond, idTemp, idZero);
    INST(&p, 81, idF32, idX0, idB, 1);
    INST(&p, 82, idV4, idX1, idX0, idA, 2);                       // insert bank 7's y into bank 5's vector
    INST(&p, 79, idV4, idX2, idX1, idX1, 3, 2, 1, 0);             // shuffle
    INST(&p, 81, idF32, idX3, idX2, 0);
    INST(&p, 169, idF32, idX4, idCond, idX3, idX0);               // select by bank 9's word
    INST(&p, 80, idV4, idX5, idX4, idX4, idX4, idX4);
    INST(&p, 62, idPosition, idX5);
    must_have(&p, 1u << 5 | 1u << 7 | 1u << 9);
}
static void attack_loops_and_returns(void) {
    // A variable written in a loop body and read after the loop; the loop bound comes from another bank.
    Program p = fixture();
    varying(&p);
    INST(&p, 59, idLocal, idX0, 7);
    read_bank(&p, idBank5, idZero, idAPtr, idA);
    INST(&p, 62, idX0, idA);
    INST(&p, 249, idEntry);
    INST(&p, 248, idEntry);
    control_word(&p);
    INST(&p, 171, idBool, idCond, idTemp, idZero);
    INST(&p, 246, idMerge, idContinue, 0);
    INST(&p, 250, idCond, idBody, idMerge);
    INST(&p, 248, idBody);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    INST(&p, 62, idX0, idB);
    INST(&p, 249, idContinue);
    INST(&p, 248, idContinue);
    INST(&p, 249, idEntry);
    INST(&p, 248, idMerge);
    INST(&p, 61, idV4, idX1, idX0);
    INST(&p, 62, idPosition, idX1);
    must_have(&p, 1u << 5 | 1u << 7 | 1u << 9);

    // A helper that returns early from inside a branch; the other return follows the merge.
    p = fixture();
    INST(&p, 57, idV4, idX0, idHelper, idNullV4);
    INST(&p, 62, idPosition, idX0);
    INST(&p, 253);
    INST(&p, 56);
    INST(&p, 54, idV4, idHelper, 0, idVecFn);
    INST(&p, 55, idV4, idArg);
    INST(&p, 248, idEntry);
    control_word(&p);
    INST(&p, 171, idBool, idCond, idTemp, idZero);
    INST(&p, 247, idMerge, 0);
    INST(&p, 250, idCond, idLeft, idMerge);
    INST(&p, 248, idLeft);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 254, idA);
    INST(&p, 248, idMerge);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    INST(&p, 254, idB);
    INST(&p, 56);
    VkPositionFacts f = analyse(&p);
    CHECK_EQ(f.may.reason, POS_OK);
    CHECK_EQ(f.may.banks, 1u << 5 | 1u << 7 | 1u << 9);
}
static void attack_calls(void) {
    // Out parameter: the helper stores its value argument through a pointer argument.
    Program p = fixture();
    varying(&p);
    INST(&p, 59, idLocal, idX0, 7);
    INST(&p, 62, idX0, idNullV4);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    INST(&p, 57, idVoid, idX1, idHelper, idX0, idB);
    INST(&p, 61, idV4, idX2, idX0);
    INST(&p, 62, idPosition, idX2);
    INST(&p, 253);
    INST(&p, 56);
    INST(&p, 54, idVoid, idHelper, 0, idVoidPtrFn);
    INST(&p, 55, idLocal, idX3);
    INST(&p, 55, idV4, idX4);
    INST(&p, 248, idEntry);
    INST(&p, 62, idX3, idX4);
    INST(&p, 253);
    INST(&p, 56);
    VkPositionFacts f = analyse(&p);
    CHECK_EQ(f.may.reason, POS_OK);
    CHECK_EQ(f.may.banks & (1u << 7), 1u << 7);
    CHECK_EQ(f.may.banks & (1u << 13), 0);

    // A Private variable written under a branch in one helper and read by another: only the condition is a bank.
    p = fixture();
    INST(&p, 62, idState, idNullV4);
    INST(&p, 57, idVoid, idX0, idWriter);
    INST(&p, 57, idV4, idX1, idReader);
    INST(&p, 62, idPosition, idX1);
    INST(&p, 253);
    INST(&p, 56);
    INST(&p, 54, idVoid, idWriter, 0, idVoidFn);
    INST(&p, 248, idEntry);
    control_word(&p);
    INST(&p, 171, idBool, idCond, idTemp, idZero);
    INST(&p, 247, idMerge, 0);
    INST(&p, 250, idCond, idLeft, idMerge);
    INST(&p, 248, idLeft);
    INST(&p, 62, idState, idUnitV4);
    INST(&p, 249, idMerge);
    INST(&p, 248, idMerge);
    INST(&p, 253);
    INST(&p, 56);
    INST(&p, 54, idV4, idReader, 0, idVec0);
    INST(&p, 248, idRight);
    INST(&p, 61, idV4, idX2, idState);
    INST(&p, 254, idX2);
    INST(&p, 56);
    f = analyse(&p);
    CHECK_EQ(f.may.reason, POS_OK);
    CHECK_EQ(f.may.banks, 1u << 9);

    // Position is only written by a helper, and the helper is only called under a branch on bank 9.
    p = fixture();
    control_word(&p);
    INST(&p, 171, idBool, idCond, idTemp, idZero);
    INST(&p, 247, idMerge, 0);
    INST(&p, 250, idCond, idLeft, idMerge);
    INST(&p, 248, idLeft);
    INST(&p, 57, idVoid, idX0, idWriter);
    INST(&p, 249, idMerge);
    INST(&p, 248, idMerge);
    INST(&p, 253);
    INST(&p, 56);
    INST(&p, 54, idVoid, idWriter, 0, idVoidFn);
    INST(&p, 248, idEntry);
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 62, idPosition, idA);
    INST(&p, 253);
    INST(&p, 56);
    f = analyse(&p);
    CHECK_EQ(f.may.reason, POS_OK);
    CHECK_EQ(f.may.banks, 1u << 5 | 1u << 9);
}
static void attack_position_lanes_and_unknown_ops(void) {
    // Position written one lane at a time from four banks; with three lanes written the position is incomplete.
    Program p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    read_bank(&p, idBank7, idOne, idBPtr, idB);
    read_bank(&p, idBank9, idOne, idCPtr, idC);
    read_bank(&p, idBank13, idOne, idVPtr, idV);
    const unsigned values[] = {idA, idB, idC, idV};
    const unsigned indexes[] = {idZero, idOne, idTwo, idThree};
    for (unsigned lane = 0; lane < 4; lane++) {
        INST(&p, 81, idF32, idX0 + 2 * lane, values[lane], 0);
        INST(&p, 65, idOutF, idX1 + 2 * lane, idPosition, indexes[lane]);
        INST(&p, 62, idX1 + 2 * lane, idX0 + 2 * lane);
        if (lane == 2) {
            Program three = p;
            INST(&three, 253);
            INST(&three, 56);
            CHECK(analyse(&three).may.reason != POS_OK);
        }
    }
    INST(&p, 253);
    INST(&p, 56);
    VkPositionFacts f = analyse(&p);
    CHECK_EQ(f.may.reason, POS_OK);
    CHECK_EQ(f.may.banks, 1u << 5 | 1u << 7 | 1u << 9 | 1u << 13);

    // An opcode the analysis does not know, with a result on the path to Position: give up with a reason.
    p = fixture();
    read_bank(&p, idBank5, idOne, idAPtr, idA);
    INST(&p, 5000, idV4, idX0, idA);
    INST(&p, 62, idPosition, idX0);
    INST(&p, 253);
    INST(&p, 56);
    CHECK_EQ(analyse(&p).may.reason, POS_UNSUPPORTED);
}
#undef INST

static uint8_t synthetic_bytes[8];
static uint8_t *mapped(uint64_t gpu, uint64_t *avail) {
    if (gpu < 0x1000 || gpu >= 0x1008) {
        *avail = 0;
        return NULL;
    }
    *avail = 4 - gpu % 4; // two virtual pages
    return synthetic_bytes + (gpu - 0x1000);
}

static void check_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        CHECK(0);
        return;
    }
    char line[2048];
    unsigned draws = 0, presents = 0, clears = 0, ends = 0, snapshots = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned tabs = 0;
        for (const char *p = line; *p; p++)
            tabs += *p == '\t';
        CHECK_EQ(tabs, 41);
        if (!strncmp(line, "bank\t", 5)) {
            const char *expect[] = {"5555555555555555", "55555555555555aa", "@2", "@2"};
            CHECK(snapshots < 4 && strstr(line, expect[snapshots]) != NULL);
            snapshots++;
        }
        if (!strncmp(line, "draw\t", 5)) {
            draws++;
            CHECK(strstr(line, "\t20\t1\t0\tok\tc5=0..16\t0\t20\t1\t0\tok\t") != NULL);
            CHECK(strstr(line, draws == 3 ? "400,0,400,400" : "0,0,400,400") || draws > 3);
        }
        presents += !strncmp(line, "present\t2\t0\t5\t", 14);
        clears += !strncmp(line, "clear\t2", 7);
        ends += !strncmp(line, "end\t", 4);
    }
    fclose(f);
    CHECK_EQ(draws, 5);
    CHECK_EQ(snapshots, 4);
    CHECK_EQ(clears, 1);
    CHECK_EQ(presents, 1);
    CHECK_EQ(ends, 1);
}

static void census(Cpu *c) {
    (void)c;
    VkBinding binds[2] = {{.kind = VKB_UNIFORM_BANK, .binding = 0},
                          {.kind = VKB_UNIFORM_BANK, .bank = 9, .binding = 1}};
    VkShader vs = {.spv = vertex, .nspv = sizeof vertex / 4, .bind = binds, .nbind = 2, .key = "synthetic-vs"};
    VkShader triangle = {.spv = fullscreen, .nspv = sizeof fullscreen / sizeof *fullscreen};
    st_previous(triangle, 0);
    st_previous(vs, 0);
    st_previous_refusals(vs);
    VkPositionInputs generated = vk_position_exact(&triangle);
    CHECK_EQ(generated.reason, POS_OK);
    CHECK_EQ(generated.banks, 0);
    CHECK_EQ(generated.attributes, 0);
    CHECK_EQ(generated.builtins, 1);   // VertexIndex
    matrix_column();
    previous_camera();
    previous_bank_views();
    previous_memory_refusals();
    previous_attacks();
    previous_other_members();
    pointer_argument();
    branches();
    varying_branch();
    skin_loop();
    memory_and_resource();
    attack_memory_shapes();
    attack_composites();
    attack_loops_and_returns();
    attack_calls();
    attack_position_lanes_and_unknown_ops();
    check_calls(vs);
    check_index();
    check_flow(vs);
    vs.nbind = 0;
    CHECK_EQ(vk_position_exact(&vs).reason, POS_RESOURCE);   // a valid shader whose binding has no known NVN source
    vs.nbind = 2;
    const unsigned banks[] = {5, 6, 7, 13, 10};
    for (unsigned i = 0; i < sizeof banks / sizeof *banks; i++) {
        binds[0].bank = (uint8_t)banks[i];
        VkPositionInputs p = vk_position_exact(&vs);
        CHECK_EQ(p.reason, POS_OK);
        CHECK_EQ(p.banks, 1u << banks[i]);
        CHECK_EQ(p.attributes, 1);
    }
    vs.nspv -= 3; // truncated module
    CHECK_EQ(vk_position_exact(&vs).reason, POS_MODULE);
    vs.nspv = sizeof vertex / 4;
    binds[0].bank = 5;
    char dir[1024], log[1100], path[1100];
    if (!st_folder("temporal", dir, sizeof dir) || !plat_mkdir_p(dir)) {
        CHECK(0);
        return;
    }
    snprintf(log, sizeof log, "%s/test.log", dir);
    snprintf(path, sizeof path, "%s/test-temporal-facts.tsv", dir);
    vk_temporal_start(log, 0, 600);
    CHECK(!vk_temporal_active && !vk_temporal_first);
    FILE *f = fopen(path, "rb");
    CHECK(!f);
    if (f) fclose(f);
    vk_temporal_start(log, 2, 600);
    CHECK(!vk_temporal_active);
    vk_temporal_present(&(GfxPresent){.frame = 1, .texview = 4});
    if (!vk_temporal_active) {
        CHECK(0);
        return;
    }
    VkNvnState saved = g_st;
    const GfxHost host = {.gpu_to_host = mapped};
    gfx_host_set(&host);
    memset(synthetic_bytes, 0x55, sizeof synthetic_bytes);
    g_st = (VkNvnState){.zt = 2};
    g_st.ubo[0][2] = (VkRange){0x1000, sizeof synthetic_bytes};
    VkTexView depth = {.depth = 1}, color = {0};
    VkRec r = {.width = 800,
               .height = 400,
               .layers = 1,
               .depth = &depth,
               .nvp = 1,
               .scissor_count = 1,
               .recorded_viewports = {{0, 0, 400, 400, 0, 1}},
               .recorded_scissors = {{{0, 0}, {800, 400}}}};
    VkShader fs = {.key = "synthetic-fs"};
    VkPipe pipe = {.stage = {&vs, &fs}};
    VkGfxKey key = {.depth_fmt = 129};
    Draw d = {.count = 3, .instances = 1};
    vk_temporal_clear(2, (VkClearRect){{{0, 0}, {800, 400}}, 0, 1}, 1);
    vk_temporal_draw(&r, &pipe, &key, &d, 1);
    synthetic_bytes[7] = 0xaa;
    g_st.nrt = 1, g_st.rt[0] = 3, r.color[0] = &color, key.color_fmt[0] = 97;
    vk_temporal_draw(&r, &pipe, &key, &d, 2);
    r.recorded_viewports[0].x = 400;
    vk_temporal_draw(&r, &pipe, &key, &d, 2);
    fs.game_composite = 1, r.depth = NULL, g_st.zt = 0, g_st.rt[0] = 4, key.depth_fmt = 0;
    vk_temporal_draw(&r, &pipe, &key, &d, 3);
    fs.game_composite = 0, r.depth = &depth, g_st.zt = 2, key.depth_fmt = 129;
    vk_temporal_draw(&r, &pipe, &key, &d, 4);
    vk_temporal_present(&(GfxPresent){.frame = 2, .texview = 4});
    vk_temporal_stop();
    g_st = saved;
    gfx_host_set(NULL);
    check_file(path);

    // The frame count closes the file by itself, and a bound range above the copy limit is reported unknown.
    g_st = (VkNvnState){.zt = 2};
    g_st.ubo[0][2] = (VkRange){0x1000, 0x4000};
    vk_temporal_start(log, 1, 2);
    CHECK(vk_temporal_active && vk_temporal_first == 1);
    vk_temporal_draw(&r, &pipe, &key, &d, 1);
    vk_temporal_present(&(GfxPresent){.frame = 1, .texview = 4});
    CHECK(vk_temporal_active);
    VkShader missing = {.key = "no-module"};
    pipe.stage[0] = &missing;
    g_st.ubo[0][2] = (VkRange){0};
    vk_temporal_draw(&r, &pipe, &key, &d, 1);
    vk_temporal_present(&(GfxPresent){.frame = 2, .texview = 4});
    CHECK(!vk_temporal_active && !vk_temporal_first);
    g_st = saved;
    f = fopen(path, "rb");
    CHECK(f != NULL);
    unsigned oversize = 0, failures = 0, resolved = 0, ends = 0;
    char line[2048];
    while (f && fgets(line, sizeof line, f)) {
        failures += strstr(line, "\tunknown\tunknown\tunknown\tno-module\t") != NULL;
        resolved += strstr(line, "\t20\t1\t0\tok\t") != NULL;
        oversize += strstr(line, "\t16384\tunknown") != NULL;
        ends += !strncmp(line, "end\t", 4);
    }
    if (f) fclose(f);
    CHECK_EQ(oversize, 1);
    CHECK_EQ(failures, 1);
    CHECK_EQ(resolved, 1);
    CHECK_EQ(ends, 1);
}
const SelfTest st_vk_temporal[] = {{"gfx-vk-temporal-facts", NULL, census}, {NULL, NULL, NULL}};
