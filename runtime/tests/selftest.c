// The self-test runner: a synthetic process (its own module window, the synthetic guest program, a heap), the tests
// run one after another on its main guest thread, and the process exit code says whether all passed.
// doc: docs/dev/reference/kernel.md#self-tests
#include "selftest.h"

#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/log.h"
#include "dispatch.h"
#include "fs/host_tree.h"
#include "hostfn.h"
#include "ipc/ipc.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "platform/platform.h"

extern const uint32_t synth_words[];
extern const uint64_t synth_word_count, synth_base;
extern const uint64_t synth_fn_addrs[];
extern const GuestFn synth_fn_ptrs[];
extern const uint64_t synth_fn_count;

#define WINDOW 0x100000ull   // the synthetic module's slot; the next WINDOW bytes are a free module slot (test_ro.c)

extern const SelfTest st_base[], st_memory[], st_sync[], st_threads[], st_guest[], st_ipc[], st_fs[], st_mods[], st_blob[],
    st_network[], st_saves[], st_services[], st_system[], st_nfp[], st_amiibo[], st_ro[], st_gfx[], st_input[], st_dsu[],
    st_switch2[], st_audio[], st_video[], st_vk[], st_vk_view[], st_vk_dlss[], st_vk_neural[], st_vk_fsr[], st_vk_xess[], st_framegen[], st_vk_parts[], st_vk_temporal[], st_vk_scene[], st_vk_pack[], st_vk_pools[], st_vk_prefetch[], st_account[], st_settings[],
    st_camera_math[], st_ui[], st_perf[], st_prof[], st_app[], st_present[], st_latency[], st_applet[], st_dispatch[], st_folders[], st_nvn_probe[], st_object_history[], st_step[], st_light[], st_hits[], st_pad_sounds[];
// Run cpu-account before the many Vulkan device restarts fill the 512 ended-thread rows.
// doc: docs/dev/reference/memory-budget.md#how-to-test-it
static const SelfTest *const GROUPS[] = {st_network, st_base,  st_memory,   st_sync,     st_threads,  st_guest,       st_ipc,
                                         st_fs,    st_mods,     st_blob,     st_saves,    st_services, st_system,      st_nfp,
                                         st_amiibo, st_ro,      st_gfx,      st_input,    st_dsu,      st_switch2,
                                         st_audio, st_video,
                                         st_account, st_vk,    st_vk_view, st_vk_dlss, st_vk_neural, st_vk_fsr, st_vk_xess, st_framegen, st_vk_parts,
                                         st_vk_temporal, st_vk_scene, st_vk_pack, st_vk_pools, st_vk_prefetch,
                                         st_camera_math, st_settings, st_ui,    st_perf,     st_prof,     st_app,         st_present, st_latency,
                                         st_applet, st_dispatch, st_folders, st_nvn_probe, st_object_history, st_step, st_light, st_hits, st_pad_sounds};

int st_failures, st_checks;
static const char *g_only;
static uint64_t g_heap, g_heap_used, g_heap_size;
static int g_setup_done;

void st_fail(const char *file, int line, const char *what, uint64_t a, uint64_t b) {
    st_failures++;
    const char *f = strrchr(file, '/');
    const char *g = strrchr(file, '\\');
    if (g > f) f = g;
    rt_say("selftest: FAILED %s:%d: %s (%#llx vs %#llx)", f ? f + 1 : file, line, what, (unsigned long long)a,
           (unsigned long long)b);
}

uint64_t st_svc_args(Cpu *c, uint32_t imm, const uint64_t *n_then_args) {
    for (uint64_t i = 0; i < n_then_args[0] && i < 8; i++) c->x[i] = n_then_args[1 + i];
    rt_svc(c, imm, c->pc);
    return c->x[0];
}

uint32_t st_call(IpcObject *o, uint32_t cmd, const IpcRequest *rq, IpcResponse *rs) {
    memset(rs, 0, sizeof *rs);
    IpcRequest q = *rq;   // the command id, as the IPC layer gives it to handlers shared by several commands
    q.cmd = cmd;
    for (int i = 0; i < o->iface->ncmds; i++) {
        if (o->iface->cmds[i].id == cmd) {
            o->iface->cmds[i].fn(o, &q, rs);
            return rs->result;
        }
    }
    rt_fatal("selftest: %s has no command %u", o->iface->name, cmd);
}

int st_folder(const char *name, char *out, size_t cap) {
    char exe[1000];
    if (!plat_exe_dir(exe, sizeof exe)) return 0;
    snprintf(out, cap, "%s/selftest-%s", exe, name);
    return plat_path_kind(out) != 2 || host_tree_remove(out);
}

uint64_t st_alloc(uint64_t size) {
    size = (size + 0xfff) & ~0xfffull;
    if (g_heap_used + size > g_heap_size)
        rt_fatal("selftest: the test heap (%#llx bytes) is full", (unsigned long long)g_heap_size);
    uint64_t a = g_heap + g_heap_used;
    g_heap_used += size;
    memset((void *)(uintptr_t)a, 0, size);
    return a;
}

uint64_t st_guest_fn(const char *name, GuestFn fn) {
    if (g_setup_done) rt_fatal("selftest: %s registered after the dispatch table was built", name);
    return rt_hostfn_register(name, fn);
}

uint32_t st_thread(Cpu *c, GuestFn fn, uint64_t arg, int prio, int core) {
    uint64_t entry = 0;
    for (int k = 0; !entry && k < 1; k++) {
        // the host function's guest address: find it by its pointer among the registered ones
        RtModule m = rt_hostfn_module();
        for (uint64_t i = 0; i < m.count; i++)
            if (m.fns[i] == fn) entry = m.addrs[i];
    }
    if (!entry) rt_fatal("selftest: a thread entry was not registered as guest code");
    uint64_t stack = st_alloc(0x10000);
    uint64_t r = st_svc(c, 0x08, 6, (uint64_t)0, entry, arg, stack + 0x10000, (uint64_t)prio, (uint64_t)(int64_t)core);
    if (r) rt_fatal("selftest: CreateThread failed (%#llx)", (unsigned long long)r);
    uint32_t h = (uint32_t)c->x[1];
    r = st_svc(c, 0x09, 1, (uint64_t)h);
    if (r) rt_fatal("selftest: StartThread failed (%#llx)", (unsigned long long)r);
    return h;
}

// 1: name is one of the names in list, separated by commas.
static int named(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; p; p = strchr(p, ','), p = p ? p + 1 : NULL)
        if (!strncmp(p, name, n) && (p[n] == ',' || !p[n])) return 1;
    return 0;
}

static void selftest_main_thread(Cpu *c) {
    uint64_t heap;
    // the heap the tests allocate from: svcSetHeapSize, as the SDK's first call does
    if (st_svc(c, 0x01, 2, (uint64_t)0, (uint64_t)(64ull << 20))) rt_fatal("selftest: SetHeapSize failed");
    heap = c->x[1];
    g_heap = heap;
    g_heap_size = 64ull << 20;
    // Every row the menu says applies at once has its module's applier registered (main.c registers them before the
    // self-tests): a "live" row without one would show a change that changes nothing.
    int live[16], nlive = cfg_menu_live_unwatched(cfg_main(), live, 16);
    for (int k = 0; k < nlive && k < 16; k++) {
        st_failures++;
        rt_say("selftest: FAILED settings: the row %s applies live but no module registered an applier for it "
               "(docs/dev/reference/settings.md#appliers-and-capabilities)", CFG_TABLE.rows[live[k]].id);
    }
    int ran = 0;
    for (unsigned gi = 0; gi < sizeof GROUPS / sizeof GROUPS[0]; gi++)
        for (const SelfTest *t = GROUPS[gi]; t->name; t++) {
            if (g_only && *g_only && !named(g_only, t->name)) continue;
            int before = st_failures, checks = st_checks;
            t->run(c);
            ran++;
            rt_say("selftest: %-28s %s (%d checks)", t->name, st_failures == before ? "ok" : "FAILED",
                   st_checks - checks);
        }
    if (!ran) {
        rt_say("selftest: no test is named \"%s\"", g_only);
        kern_exit_process(2, "no such self-test");
    }
    rt_say("selftest: %d tests, %d checks, %d failed", ran, st_checks, st_failures);
    kern_exit_process(st_failures ? 1 : 0, st_failures ? "self-tests failed" : "self-tests passed");
}

// The tests' folders beside the program have fixed names and some of their files stay open to the end, so two runs of
// one program at a time break each other. The second waits here for the first; 1 when this run is the only one.
// doc: docs/dev/reference/kernel.md#self-tests
int selftest_alone(void) {
    enum { WAIT_S = 100, STEP_MS = 200 };   // a whole run takes about 70 s (2026-12-30)
    char path[1100];
    if (!plat_exe_dir(path, 1000)) return 0;
    strcat(path, "/selftest.lock");
    for (int waited = 0, taken = 0, refused = 0; waited <= WAIT_S * 1000; waited += STEP_MS) {
        if (plat_file_lock(path, &taken)) return 1;   // held until the process ends
        // refused once or twice is Windows removing the first run's file as it ends
        if (!taken && ++refused == 5) {
            rt_say("selftest: cannot write %s: is the folder read-only?", path);
            return 0;
        }
        if (!waited && taken) rt_say("selftest: another run of this program is under way; waiting for it to end");
        plat_sleep_ns(STEP_MS * 1000000ull);
    }
    rt_say("selftest: the other run did not end in %d s; run this one again after it", WAIT_S);
    return 0;
}

int selftest_main(const char *only) {
    g_only = only;
    // the services' saves and the system language: a folder of the self-tests' own, and a language set here
    char saves[1100];
    if (!st_folder("saves", saves, sizeof saves)) return 2;
    cfg_set("save-dir", saves, "self-tests");
    cfg_set("language", "fr-CA", "self-tests");
    // the tests' own made-up shaders and captures stay out of the game's folders (build/shaders, build/captures)
    char shaders[1100], captures[1100];
    if (!st_folder("shaders", shaders, sizeof shaders) || !st_folder("captures", captures, sizeof captures)) return 2;
    cfg_set("shader-dir", shaders, "self-tests");
    cfg_set("capture-dir", captures, "self-tests");
    // the shipped pipeline list holds the game's shaders: the tests' back ends read a list of their own (none unless
    // gfx-vk-prewarm writes one), never the repository's or the one beside the program
    char states[1100];
    if (!st_folder("states", states, sizeof states)) return 2;
    snprintf(states + strlen(states), sizeof states - strlen(states), "/pipeline-states.txt");
    cfg_set("vk-pipeline-states", states, "self-tests");
    if (!mem_init(synth_base, synth_base + 2 * WINDOW)) return 2;
    if (!mem_module_commit(synth_base, WINDOW)) return 2;
    memcpy((void *)(uintptr_t)synth_base, synth_words, synth_word_count * 4);
    mem_module_seal("synth", synth_base, synth_word_count * 4, 0x1000, WINDOW, 0);   // code page, then data
    KProcessInfo p = {.program_id = 0x0100000000001000ull, .main_priority = 44, .main_core = 0,
                      .main_stack_size = 0x100000, .prio_hi = 28, .prio_lo = 59, .core_mask = 0x3f,
                      .handle_table_size = 512};
    if (!only || !*only || !strcmp(only, "wait-stats") || !strcmp(only, "mutex-spin"))
        cfg_set("wait-stats", "1", "wait counters self-test");
    kern_init(&p);
    MemRange hf = mem_region("hostfn");
    rt_hostfn_window(hf.base, hf.size);
    uint64_t entry = rt_hostfn_register("<selftest main>", selftest_main_thread);
    for (unsigned gi = 0; gi < sizeof GROUPS / sizeof GROUPS[0]; gi++)
        for (const SelfTest *t = GROUPS[gi]; t->name; t++)
            if (t->setup) t->setup();
    ipc_init();
    static RtModule mods[3];
    mods[0] = (RtModule){"synth", synth_base, WINDOW, synth_fn_addrs, synth_fn_ptrs, synth_fn_count};
    mods[1] = rt_hostfn_module();
    mods[2] = (RtModule){"selftest-slot", synth_base + WINDOW, WINDOW, NULL, NULL, 0};   // test_dispatch.c fills it
    g_setup_done = 1;
    rt_dispatch_init(mods, 3);
    kern_run_main(entry);
}
