// fsp-srv: the file system service (nn::fssrv::sf::IFileSystemProxy) and the storages it opens. Only what the boot
// reaches: the game's RomFS as a storage, and its user's save (fsp_fs.c). doc: docs/dev/reference/services.md#fsp-srv
// Written for mtf-recomp-v2 from switchbrew's "Filesystem services" (command ids) and Atmosphère's fs results; no
// code copied.
#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/result.h"
#include "applet_controller.h"
#include "dispatch.h"
#include "fs/fs_results.h"
#include "fs/romfs.h"
#include "fs/save_store.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "services.h"


// ---- IStorage over the RomFS image
static void st_read(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    int64_t off, size;
    IpcBuf b = ipc_out_buffer(rq, 0);
    if (!ipc_in(rq, &off, 0, 8) || !ipc_in(rq, &size, 8, 8)) {
        rs->result = R_FS_INVALID_SIZE;
        return;
    }
    if (off < 0) {
        rs->result = R_FS_INVALID_OFFSET;
        return;
    }
    if (size < 0 || (uint64_t)size > b.size) {
        rs->result = R_FS_INVALID_SIZE;
        return;
    }
    if (size == 0) return;
    if (!b.addr) {
        rs->result = R_FS_NULLPTR;
        return;
    }
    static int trace = -1;
    if (trace < 0) trace = cfg_bool("trace-ipc");
    if (trace) rt_log("fsp-srv: RomFS read %#llx+%#llx", (unsigned long long)off, (unsigned long long)size);
    if ((uint64_t)off > romfs_size() || (uint64_t)size > romfs_size() - (uint64_t)off) {
        rs->result = R_FS_OUT_OF_RANGE;
        return;
    }
    if (!mem_guest_ok(b.addr, (uint64_t)size, 1)) {
        rs->result = R_INVALID_CURRENT_MEMORY;
        return;
    }
    kern_core_leave();   // file I/O: the guest thread holds no virtual core while it waits for the disk
    int ok = romfs_read((uint64_t)off, (void *)(uintptr_t)b.addr, (uint64_t)size);
    kern_core_enter();
    if (!ok) kern_exit_process(81, "a RomFS read failed on the host (the game copy moved or is unreadable?)");
}

static void st_get_size(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    int64_t n = (int64_t)romfs_size();
    IPC_OUT(rs, n);
}

static const IpcCommand STORAGE_CMDS[] = {
    {0, "Read", st_read},
    {4, "GetSize", st_get_size},
};
static const IpcInterface STORAGE = {"nn::fssrv::sf::IStorage (RomFS)", STORAGE_CMDS, COUNT(STORAGE_CMDS),
                                     FSP_POINTER_BUFFER, 0, NULL};

// ---- IFileSystemProxy
static void fsp_set_current_process(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    rt_log("fsp-srv: SetCurrentProcess (process %#llx)", (unsigned long long)rq->pid);
    rs->result = R_OK;
}

static void fsp_open_data_storage(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    static int opened;
    if (!opened) {
        char dir[1100];
        snprintf(dir, sizeof dir, "%s/romfs", cfg_str("game-dir"));
        if (!romfs_open(dir)) {
            rs->result = R_FS_TARGET_NOT_FOUND;
            return;
        }
        opened = 1;
    }
    ipc_object_return(rs, ipc_object_new(&STORAGE, NULL));
}

static void fsp_get_global_access_log_mode(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint32_t mode = 0;   // a retail console logs no file system access
    IPC_OUT(rs, mode);
}

// doc: docs/dev/reference/saves.md#a-save-that-cannot-be-written
static void tell_unwritten(const char *dir) {
    if (!applet_show_notice("ui.save.unwritten.title", "ui.save.unwritten.body", dir))
        rt_log("save: no screen to tell the player on");
}

// 51 OpenSaveDataFileSystem(u8 SaveDataSpaceId, SaveDataAttribute) -> IFileSystem. The attribute (0x40 bytes):
// u64 program id (0: the caller's), UserId (16 bytes), u64 system save id, u8 type, u8 rank, u16 index.
// An application's account save exists from its first launch with that user (the system creates it as the title's
// control data asks); this host makes it at the first open, empty, in <save-dir>/<program id>/account-<user id>.
static void fsp_open_save_data_file_system(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t space = 0, attr[0x40] = {0};
    if (!ipc_in(rq, &space, 0, 1) || !ipc_in(rq, attr, 8, sizeof attr)) {
        rs->result = R_FS_INVALID_SIZE;
        return;
    }
    uint64_t program, own = kern_process()->program_id;
    memcpy(&program, attr, 8);
    uint8_t type = attr[0x20], rank = attr[0x21];
    uint16_t index;
    memcpy(&index, attr + 0x22, 2);
    if (space != 1) {   // User: the only space an application's own saves live in (switchbrew SaveDataSpaceId)
        rs->result = R_FS_INVALID_SAVE_DATA_SPACE_ID;
        return;
    }
    if (type != 1 || rank || index || (program && program != own))
        rt_fatal("fsp-srv: OpenSaveDataFileSystem of a save this host does not keep (type %u, rank %u, index %u, "
                 "program %016llx)", type, rank, index, (unsigned long long)program);
    if (!account_is_user(attr + 8)) {   // no such user: no such save
        rs->result = R_FS_TARGET_NOT_FOUND;
        return;
    }
    char dir[1200], uid[33];
    for (int i = 0; i < 16; i++) snprintf(uid + 2 * i, 3, "%02x", attr[8 + i]);   // the UserId's bytes in order
    snprintf(dir, sizeof dir, "%s/%016llX/account-%s", cfg_str("save-dir"), (unsigned long long)own, uid);
    SaveFs *s;
    kern_core_leave();
    save_watch_failure(tell_unwritten);
    rs->result = save_open(dir, &s);
    if (!rs->result && *cfg_str("save-backup-dir")) {
        char keep[1200];
        snprintf(keep, sizeof keep, "%s/%016llX/account-%s", cfg_str("save-backup-dir"), (unsigned long long)own, uid);
        save_keep_backups(s, keep);
    }
    kern_core_enter();
    if (rs->result == SAVE_IN_USE)
        rt_fatal("save: %s is open in another copy of the game. Close that one first.", dir);
    if (rs->result && rs->result != R_FS_TARGET_LOCKED)
        rt_fatal("save: cannot prepare %s on the host. Check current and its commit folder before retrying.", dir);
    if (!rs->result) ipc_object_return(rs, fsp_save_fs_new(s));
}

static const IpcCommand FSP_CMDS[] = {
    {1, "SetCurrentProcess", fsp_set_current_process},
    {51, "OpenSaveDataFileSystem", fsp_open_save_data_file_system},
    {200, "OpenDataStorageByCurrentProcess", fsp_open_data_storage},
    {1005, "GetGlobalAccessLogMode", fsp_get_global_access_log_mode},   // 1006 is OutputAccessLogToSdCard
};
static const IpcInterface FSP = {"fsp-srv (nn::fssrv::sf::IFileSystemProxy)", FSP_CMDS, COUNT(FSP_CMDS),
                                 FSP_POINTER_BUFFER, 0, NULL};

IpcObject *fsp_srv_new(void) { return ipc_object_new(&FSP, NULL); }
