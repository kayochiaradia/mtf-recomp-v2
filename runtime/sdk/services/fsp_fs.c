// fsp-srv's file system interfaces over a save (nn::fssrv::sf::IFileSystem, IFile, IDirectory): the commands map
// onto the save store (runtime/sdk/fs/save_store.c), which holds the files on the host and journals them as the
// console does. doc: docs/dev/reference/fs.md#save-file-systems
//
// Written for mtf-recomp-v2 from switchbrew's "Filesystem services" (command ids, arguments, the DirectoryEntry
// layout) and libnx's fs.c (ISC: the argument structs' field order); no code copied.
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "fs/save_store.h"
#include "memory/mem.h"
#include "services.h"

#define DIR_ENTRY_SIZE 0x310   // nn::fs::DirectoryEntry: name[0x301], pad, s8 type at 0x304, s64 size at 0x308

// The k-th path argument (an X buffer holding a NUL-terminated string), normalized into out
static uint32_t path_arg(const IpcRequest *rq, int k, char *out) {
    IpcBuf b = ipc_in_buffer(rq, k);
    if (!b.addr || !b.size || !mem_guest_ok(b.addr, b.size, 0)) return R_FS_NULLPTR;
    char raw[SAVE_PATH_MAX + 2] = {0};
    memcpy(raw, (const void *)(uintptr_t)b.addr, b.size < sizeof raw - 1 ? b.size : sizeof raw - 1);
    return save_path_ok(raw, out);
}

// ---- IFile: holds a reference to its IFileSystem, so the save stays open while a file of it is (as the console's
// file objects keep their file system)
typedef struct {
    SaveFile *f;
    IpcObject *fs;
} File;
#define FILE_OF(self) (((File *)(self)->state)->f)

static void file_read(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    int64_t off, size;
    IpcBuf b = ipc_out_buffer(rq, 0);
    if (!ipc_in(rq, &off, 8, 8) || !ipc_in(rq, &size, 16, 8) || off < 0) {
        rs->result = R_FS_INVALID_OFFSET;
        return;
    }
    if (size < 0 || (uint64_t)size > b.size) {
        rs->result = R_FS_INVALID_SIZE;
        return;
    }
    if (size && !mem_guest_ok(b.addr, (uint64_t)size, 1)) {
        rs->result = R_FS_NULLPTR;
        return;
    }
    uint64_t got = 0;
    kern_core_leave();   // host file I/O: the guest core is free meanwhile
    rs->result = save_file_read(FILE_OF(self), (uint64_t)off, (void *)(uintptr_t)b.addr, (uint64_t)size, &got);
    kern_core_enter();
    if (!rs->result) IPC_OUT(rs, got);
}

// 1 Write(u32 option: bit 0 flush, s64 offset, s64 size, A buffer)
static void file_write(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    uint32_t option = 0;
    int64_t off, size;
    IpcBuf b = ipc_in_buffer(rq, 0);
    if (!ipc_in(rq, &option, 0, 4) || !ipc_in(rq, &off, 8, 8) || !ipc_in(rq, &size, 16, 8) || off < 0) {
        rs->result = R_FS_INVALID_OFFSET;
        return;
    }
    if (size < 0 || (uint64_t)size > b.size || (size && !mem_guest_ok(b.addr, (uint64_t)size, 0))) {
        rs->result = R_FS_INVALID_SIZE;
        return;
    }
    kern_core_leave();
    rs->result = save_file_write(FILE_OF(self), (uint64_t)off, (const void *)(uintptr_t)b.addr, (uint64_t)size, option & 1);
    kern_core_enter();
}

static void file_flush(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    rs->result = save_file_flush(FILE_OF(self));
}

static void file_set_size(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    int64_t n;
    if (!ipc_in(rq, &n, 0, 8) || n < 0) {
        rs->result = R_FS_INVALID_SIZE;
        return;
    }
    rs->result = save_file_set_size(FILE_OF(self), (uint64_t)n);
}

static void file_get_size(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    uint64_t n = 0;
    rs->result = save_file_size(FILE_OF(self), &n);
    if (!rs->result) IPC_OUT(rs, n);
}

static void file_destroy(IpcObject *self) {
    File *f = self->state;
    save_file_close(f->f);
    ipc_object_unref(f->fs);
    free(f);
}

static const IpcCommand FILE_CMDS[] = {
    {0, "Read", file_read},       {1, "Write", file_write},     {2, "Flush", file_flush},
    {3, "SetSize", file_set_size}, {4, "GetSize", file_get_size},
};
static const IpcInterface FILE_IF = {"nn::fssrv::sf::IFile (save)", FILE_CMDS, COUNT(FILE_CMDS),
                                      FSP_POINTER_BUFFER, 0, file_destroy};

// ---- IDirectory: the entries are listed when it opens, as the console's directory reads them in order
typedef struct {
    SaveEntry *e;
    int64_t n, at;
} Dir;

static void dir_read(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    Dir *d = self->state;
    IpcBuf b = ipc_out_buffer(rq, 0);
    int64_t room = (int64_t)(b.size / DIR_ENTRY_SIZE), count = 0;
    for (; count < room && d->at < d->n; count++, d->at++) {
        uint8_t ent[DIR_ENTRY_SIZE] = {0};
        const SaveEntry *e = &d->e[d->at];
        memcpy(ent, e->name, strlen(e->name));
        ent[0x304] = e->type;
        memcpy(ent + 0x308, &e->size, 8);
        uint64_t at = b.addr + (uint64_t)count * DIR_ENTRY_SIZE;
        if (!mem_guest_ok(at, DIR_ENTRY_SIZE, 1)) {
            rs->result = R_FS_NULLPTR;
            return;
        }
        memcpy((void *)(uintptr_t)at, ent, DIR_ENTRY_SIZE);
    }
    IPC_OUT(rs, count);
}

static void dir_get_entry_count(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    Dir *d = self->state;
    int64_t n = d->n;   // all of them, also those already read (as the console's directory counts)
    IPC_OUT(rs, n);
}

static void dir_destroy(IpcObject *self) {
    Dir *d = self->state;
    free(d->e);
    free(d);
}

static const IpcCommand DIR_CMDS[] = {
    {0, "Read", dir_read},
    {1, "GetEntryCount", dir_get_entry_count},
};
static const IpcInterface DIR_IF = {"nn::fssrv::sf::IDirectory (save)", DIR_CMDS, COUNT(DIR_CMDS),
                                     FSP_POINTER_BUFFER, 0, dir_destroy};

// ---- IFileSystem
#define FS_PATH_CMD(fn, call)                                                                                          \
    static void fn(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {                                          \
        char p[SAVE_PATH_MAX + 1];                                                                                     \
        SaveFs *s = self->state;                                                                                       \
        if ((rs->result = path_arg(rq, 0, p))) return;                                                                 \
        rs->result = call;                                                                                             \
    }
FS_PATH_CMD(fs_delete_file, save_delete_file(s, p))
FS_PATH_CMD(fs_create_directory, save_create_dir(s, p))
FS_PATH_CMD(fs_delete_directory, save_delete_dir(s, p, 0))
FS_PATH_CMD(fs_delete_directory_recursively, save_delete_dir(s, p, 1))
FS_PATH_CMD(fs_clean_directory_recursively, save_clean_dir(s, p))

// 0 CreateFile(u32 option, s64 size, X path)
static void fs_create_file(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    char p[SAVE_PATH_MAX + 1];
    int64_t size;
    if ((rs->result = path_arg(rq, 0, p))) return;
    if (!ipc_in(rq, &size, 8, 8) || size < 0) {
        rs->result = R_FS_INVALID_SIZE;
        return;
    }
    rs->result = save_create_file(self->state, p, (uint64_t)size);
}

static void fs_rename(IpcObject *self, const IpcRequest *rq, IpcResponse *rs, int dir) {
    char a[SAVE_PATH_MAX + 1], b[SAVE_PATH_MAX + 1];
    if ((rs->result = path_arg(rq, 0, a)) || (rs->result = path_arg(rq, 1, b))) return;
    rs->result = save_rename(self->state, a, b, dir);
}
static void fs_rename_file(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) { fs_rename(self, rq, rs, 0); }
static void fs_rename_directory(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) { fs_rename(self, rq, rs, 1); }

static void fs_get_entry_type(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    char p[SAVE_PATH_MAX + 1];
    uint32_t type = 0;
    if ((rs->result = path_arg(rq, 0, p)) || (rs->result = save_entry_type(self->state, p, &type))) return;
    IPC_OUT(rs, type);
}

// 8 OpenFile(u32 mode: 1 read, 2 write, 4 allow append, X path) -> IFile
static void fs_open_file(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    char p[SAVE_PATH_MAX + 1];
    uint32_t mode = 0;
    SaveFile *f;
    if ((rs->result = path_arg(rq, 0, p))) return;
    ipc_in(rq, &mode, 0, 4);
    if ((rs->result = save_file_open(self->state, p, (int)mode, &f))) return;
    File *file = malloc(sizeof *file);
    if (!file) rt_fatal("fsp-srv: out of host memory");
    *file = (File){f, ipc_object_ref(self)};
    ipc_object_return(rs, ipc_object_new(&FILE_IF, file));
}

// 9 OpenDirectory(u32 mode: 1 folders, 2 files, X path) -> IDirectory
static void fs_open_directory(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    char p[SAVE_PATH_MAX + 1];
    uint32_t mode = 0;
    if ((rs->result = path_arg(rq, 0, p))) return;
    ipc_in(rq, &mode, 0, 4);
    Dir *d = calloc(1, sizeof *d);
    if (!d) rt_fatal("fsp-srv: out of host memory");
    if ((rs->result = save_list(self->state, p, (int)(mode & 3), &d->e, &d->n))) {
        free(d);
        return;
    }
    ipc_object_return(rs, ipc_object_new(&DIR_IF, d));
}

static void fs_commit(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)rq;
    kern_core_leave();
    rs->result = save_commit(self->state);
    kern_core_enter();
}

static void fs_destroy(IpcObject *self) { save_close(self->state); }

static const IpcCommand FS_CMDS[] = {
    {0, "CreateFile", fs_create_file},
    {1, "DeleteFile", fs_delete_file},
    {2, "CreateDirectory", fs_create_directory},
    {3, "DeleteDirectory", fs_delete_directory},
    {4, "DeleteDirectoryRecursively", fs_delete_directory_recursively},
    {5, "RenameFile", fs_rename_file},
    {6, "RenameDirectory", fs_rename_directory},
    {7, "GetEntryType", fs_get_entry_type},
    {8, "OpenFile", fs_open_file},
    {9, "OpenDirectory", fs_open_directory},
    {10, "Commit", fs_commit},
    {13, "CleanDirectoryRecursively", fs_clean_directory_recursively},
};
static const IpcInterface FS_IF = {"nn::fssrv::sf::IFileSystem (save)", FS_CMDS, COUNT(FS_CMDS),
                                    FSP_POINTER_BUFFER, 0, fs_destroy};

IpcObject *fsp_save_fs_new(SaveFs *s) { return ipc_object_new(&FS_IF, s); }
