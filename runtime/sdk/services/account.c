// acc:u0: user accounts for an application (nn::account::IAccountServiceForApplication and the IProfile it hands
// out). The console has one user (account_store.c), as one set up with a single user.
// doc: docs/dev/reference/services.md#accu0
//
// Written for mtf-recomp-v2 from switchbrew's "Account services" (command ids, arguments, the ProfileBase and UserData
// layouts) and "Error codes" (module 124); no code copied.
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "base/result.h"
#include "services.h"

#define R_ACCOUNT_NULL_ARGUMENT R_ACCOUNT(20)    // switchbrew Error codes: 124-20
#define R_ACCOUNT_USER_NOT_FOUND R_ACCOUNT(100)  // 124-100
#define USER_COUNT_MAX 8                          // nn::account::UserCountMax

typedef struct {
    int app_info;   // InitializeApplicationInfo* was called (the SDK does it once, in nn::account::Initialize*)
} AccState;

static int uid_in(const IpcRequest *rq, uint8_t uid[16]) { return ipc_in(rq, uid, 0, 16); }

// ---- IProfile (for the one user)
// 0 Get(C buffer UserData, 0x80 bytes) -> ProfileBase; 1 GetBase() -> ProfileBase. UserData is the icon choice; this
// user has the zero UserData (a Mii icon, id 0, nothing else set).
static void profile_get(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t data[0x80] = {0};
    ipc_write_out(rq, rs, 0, data, sizeof data);
    ipc_out(rs, account_user()->profile, ACCOUNT_PROFILE_SIZE);
}
static void profile_get_base(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    ipc_out(rs, account_user()->profile, ACCOUNT_PROFILE_SIZE);
}

// 10 GetImageSize() -> u32; 11 LoadImage(B buffer) -> u32: the image's size, and as much of it as the buffer holds
// (nn::account::LoadProfileImage reads the u32 as the size; sdk+0x184f20). The image: account_store.c.
static void profile_image_size(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint64_t n;
    account_image(&n);
    uint32_t size = (uint32_t)n;
    IPC_OUT(rs, size);
}
static void profile_load_image(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint64_t n;
    const uint8_t *img = account_image(&n);
    ipc_write_out(rq, rs, 0, img, n);
    uint32_t size = (uint32_t)n;
    IPC_OUT(rs, size);
}

static const IpcCommand PROFILE_CMDS[] = {
    {0, "Get", profile_get},
    {1, "GetBase", profile_get_base},
    {10, "GetImageSize", profile_image_size},
    {11, "LoadImage", profile_load_image},
};
static const IpcInterface PROFILE = {"nn::account::profile::IProfile", PROFILE_CMDS, COUNT(PROFILE_CMDS), 0, 0, NULL};

// ---- IManagerForApplication (the user's network service account, through BaaS). This user has no Nintendo Account
// linked: a console offline since setup.
static void account_available(IpcObject *o, const IpcRequest *q, IpcResponse *s) {
    // The SDK maps this result to success and false (sdk+0x189d10).
    s->result = R_ACCOUNT(200);
}
static const IpcCommand MANAGER_CMDS[] = {{0, "CheckAvailability", account_available}};
static const IpcInterface MANAGER = {"nn::account::baas::IManagerForApplication", MANAGER_CMDS, COUNT(MANAGER_CMDS), 0, 0, NULL};

// ---- IAccountServiceForApplication
static void acc_get_user_count(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    int32_t n = 1;
    IPC_OUT(rs, n);
}

// 1 GetUserExistence(Uid) -> bool
static void acc_get_user_existence(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t uid[16];
    if (!uid_in(rq, uid)) {
        rs->result = R_ACCOUNT_NULL_ARGUMENT;
        return;
    }
    uint8_t exists = (uint8_t)account_is_user(uid);
    IPC_OUT(rs, exists);
}

// 2 ListAllUsers(C buffer of Uid): the users in order, the rest of the array the zero Uid
static void acc_list_all_users(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t list[USER_COUNT_MAX * 16] = {0};
    memcpy(list, account_user()->uid, 16);
    ipc_write_out(rq, rs, 0, list, sizeof list);
}

// 5 GetProfile(Uid) -> IProfile
static void acc_get_profile(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t uid[16];
    if (!uid_in(rq, uid)) {
        rs->result = R_ACCOUNT_NULL_ARGUMENT;
        return;
    }
    if (!account_is_user(uid)) {
        rs->result = R_ACCOUNT_USER_NOT_FOUND;
        return;
    }
    ipc_object_return(rs, ipc_object_new(&PROFILE, NULL));
}

// 101 GetBaasAccountManagerForApplication(Uid) -> IManagerForApplication
static void acc_get_baas_manager(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t uid[16];
    if (!uid_in(rq, uid)) {
        rs->result = R_ACCOUNT_NULL_ARGUMENT;
        return;
    }
    if (!account_is_user(uid)) {
        rs->result = R_ACCOUNT_USER_NOT_FOUND;
        return;
    }
    ipc_object_return(rs, ipc_object_new(&MANAGER, NULL));
}

// 100 InitializeApplicationInfoV0, 140 InitializeApplicationInfo, 160 InitializeApplicationInfoV2: the client's
// process id (sent with the request) and a reserved u64; no output. The console looks the process up to learn the
// application; here there is one process, the game.
static void acc_initialize_application_info(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    AccState *st = self->state;
    if (!rq->send_pid) {
        rs->result = R_INVALID_HANDLE;
        return;
    }
    st->app_info = 1;
    rt_log("acc:u0: InitializeApplicationInfo (process %#llx)", (unsigned long long)rq->pid);
}

// 150 IsUserAccountSwitchLocked() -> bool: whether the title's control data (NACP UserAccountSwitchLock) forbids
// changing the user while it runs. A .nup carries no control data; answered with the NACP's default, unlocked
// (services.md#accu0, assumptions). Nothing on this host switches users either way.
static void acc_is_user_account_switch_locked(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint8_t locked = 0;
    IPC_OUT(rs, locked);
}

static void acc_destroy(IpcObject *self) { free(self->state); }

static const IpcCommand ACC_CMDS[] = {
    {0, "GetUserCount", acc_get_user_count},
    {1, "GetUserExistence", acc_get_user_existence},
    {2, "ListAllUsers", acc_list_all_users},
    {5, "GetProfile", acc_get_profile},
    {100, "InitializeApplicationInfoV0", acc_initialize_application_info},
    {101, "GetBaasAccountManagerForApplication", acc_get_baas_manager},
    {140, "InitializeApplicationInfo", acc_initialize_application_info},
    {150, "IsUserAccountSwitchLocked", acc_is_user_account_switch_locked},
    {160, "InitializeApplicationInfoV2", acc_initialize_application_info},
};
static const IpcInterface ACC = {"acc:u0 (nn::account::IAccountServiceForApplication)", ACC_CMDS, COUNT(ACC_CMDS), 0, 0,
                                 acc_destroy};

IpcObject *acc_u0_new(void) {
    AccState *st = calloc(1, sizeof *st);
    if (!st) rt_fatal("acc:u0: out of host memory");
    return ipc_object_new(&ACC, st);
}
