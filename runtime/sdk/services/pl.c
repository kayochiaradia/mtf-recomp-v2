// pl:u, nn::pl::sharedresource::detail::IPlatformSharedResourceManager: the platform's shared resources. The game
// reaches the built-in fonts through it (GetSharedFontLoadState -> GetBuiltInFontData): the shared memory that holds
// them and where each font lies. Command ids and argument layouts are read from the SDK's client (sdk+0x521e30 and
// the proxy's methods). doc: docs/dev/reference/fonts.md
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "pl_fonts.h"
#include "services.h"

// 2000: the shared memory's handle (copied to the client, which maps it read-only) and its size (raw u32). The name
// is not in the SDK; the client calls it from GetBuiltInFontData before the first font (sdk+0x521090).
static void get_shared_memory(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    (void)rq;
    uint32_t size = 0, h = 0;
    KObject *shm = pl_fonts_shmem(&size);
    rs->result = kern_handle_add(shm, &h);
    if (rs->result) return;
    rs->copy[rs->ncopy++] = h;
    IPC_OUT(rs, size);
}

// 2010: a built-in font. In: u8 type, u8 a flag (GetBuiltInFontData's bool). Out: u8 loaded, then at 4 the font's
// record: u8 type, u8 the flag, u32 offset in the shared memory (at 8), u32 size (at 12) (sdk+0x52264c; the client
// unpacks it at sdk+0x520ff0).
static void get_built_in_font(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    uint8_t in[2];
    if (!ipc_in(rq, in, 0, 2)) {
        rs->result = R_INVALID_SIZE;   // as the other services answer a short raw input
        return;
    }
    PlFont f;
    if (!pl_font(in[0], &f))
        rt_fatal("pl:u: built-in font type %u asked for (flag %u): the console's answer for a type outside 0..5 is not "
                 "established", in[0], in[1]);
    struct { uint8_t loaded, pad[3], type, flag, pad2[2]; uint32_t offset, size; } out = {0};
    out.loaded = 1;
    out.type = in[0];
    out.flag = in[1];   // assumption: the record carries the flag asked with (the game asks with 0)
    out.offset = f.offset;
    out.size = f.size;
    static int logged[PL_FONT_TYPES];
    if (!logged[in[0]]++) rt_log("pl:u: built-in font type %u (flag %u): %u bytes at %#x", in[0], in[1], f.size,
                                 f.offset);
    IPC_OUT(rs, out);
}

static const IpcCommand CMDS[] = {
    {2000, "GetSharedMemory", get_shared_memory},
    {2010, "GetBuiltInFontData", get_built_in_font},
};
static const IpcInterface MANAGER = {"pl:u (nn::pl::sharedresource::detail::IPlatformSharedResourceManager)", CMDS,
                                     COUNT(CMDS), 0, 0, NULL};

IpcObject *pl_u_new(void) { return ipc_object_new(&MANAGER, NULL); }
