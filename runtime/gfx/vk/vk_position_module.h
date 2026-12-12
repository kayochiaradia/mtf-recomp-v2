// Indexed SPIR-V declarations and directly identifiable storage for the Position dependency analysis.
#pragma once
#include "vk_position_inputs.h"

enum {
    SpUndef = 1, SpImport = 11, SpExt = 12, SpEntry = 15, SpVoid = 19, SpInt = 21, SpFloat, SpVector, SpMatrix,
    SpArray = 28, SpRuntimeArray, SpStruct, SpPointer = 32, SpFunctionType,
    SpTrue = 41, SpFalse, SpConstant, SpComposite, SpNull = 46,
    SpFunction = 54, SpParameter, SpEnd, SpCall, SpVariable = 59, SpLoad = 61, SpStore,
    SpChain = 65, SpInBounds, SpPtrChain, SpLength = 68, SpInBoundsPtrChain = 70, SpDecorate = 71, SpMember,
    SpShuffle = 79, SpConstruct, SpExtract, SpInsert, SpCopy, SpImageWrite = 99,
    SpPhi = 245, SpLoop, SpSelection, SpLabel, SpBranch, SpConditional, SpSwitch,
    SpReturn = 253, SpReturnValue, SpUnreachable
};
enum { ScSampler, ScInput, ScUniform, ScOutput, ScPrivate = 6, ScFunction, ScStorage = 12 };
typedef struct {
    uint32_t matrix_stride, component_stride;
    int row_major;
} PositionLayout;
typedef struct {
    const uint32_t *def;
    PositionLayout layout;
    uint32_t type, owner, root, offset, stride, location, builtin, binding, set;
    uint32_t position_member, lanes, callers;
    int member_pending, reachable;
} PositionId;
typedef struct {
    const VkShader *shader;
    PositionId *id;
    uint32_t bound, entry;
    uint32_t target_location;
    int target_varying;
    size_t declarations;
} PositionModule;
static inline unsigned sp_op(const uint32_t *i) { return i[0] & 65535; }
static inline unsigned sp_len(const uint32_t *i) { return i[0] >> 16; }
static inline int sp_id(const PositionModule *m, uint32_t id) { return id && id < m->bound; }
static inline unsigned sp_storage(const PositionModule *m, uint32_t id) {
    const uint32_t *p = m->id[m->id[id].type].def;
    return p && sp_op(p) == SpPointer ? p[2] : UINT32_MAX;
}
VkPositionReason vk_position_module(PositionModule *m, const VkShader *s);
void vk_position_source(const PositionModule *m, uint32_t root, uint32_t offset, uint32_t type,
                        PositionLayout layout, VkPositionFacts *out);

