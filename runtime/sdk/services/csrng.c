// csrng: the random number service (nn::spl::detail::IRandomInterface). The bytes come from the host's CSPRNG
// through the platform layer (plat_random), as the console's come from its hardware generator.
// doc: docs/dev/reference/services.md#csrng
// Written for mtf-recomp-v2 from switchbrew's "SPL services" page (csrng: command 0 GenerateRandomBytes, one output
// buffer of type 0xA); no code copied.
#include "base/log.h"
#include "base/result.h"
#include "dispatch.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "services.h"

// One request fills at most this many bytes with a single call to the platform; a larger buffer is filled in
// pieces. The console states no limit (switchbrew).
#define CHUNK 0x1000

// 0 GenerateRandomBytes() with one output buffer (B): fills the whole buffer. An empty buffer is success with
// nothing written. A buffer that is not writable guest memory is the client's fault: the kernel would refuse the
// mapping (R_INVALID_ADDRESS, an assumption: docs/dev/reference/services.md#csrng).
static void generate_random_bytes(IpcObject *self, const IpcRequest *rq, IpcResponse *rs) {
    (void)self;
    IpcBuf b = ipc_out_buffer(rq, 0);
    if (!b.size) return;
    if (!mem_guest_ok(b.addr, b.size, 1)) {
        rs->result = R_INVALID_ADDRESS;
        return;
    }
    for (uint64_t done = 0; done < b.size;) {
        uint64_t n = b.size - done < CHUNK ? b.size - done : CHUNK;
        if (!plat_random((void *)(uintptr_t)(b.addr + done), (size_t)n))
            rt_fatal("csrng: the computer's random number generator failed; refusing to hand out weak random bytes");
        done += n;
    }
}

static const IpcCommand CMDS[] = {
    {0, "GenerateRandomBytes", generate_random_bytes},
};
static const IpcInterface SERVICE = {"csrng (nn::spl::detail::IRandomInterface)", CMDS, COUNT(CMDS), 0, 0, NULL};

IpcObject *csrng_new(void) { return ipc_object_new(&SERVICE, NULL); }
