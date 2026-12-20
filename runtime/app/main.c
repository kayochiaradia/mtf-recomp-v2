// mtf-recomp's main: options, the run's log, the watchdog, the crash and fatal-error hooks, then either the
// self-tests or the game's boot. The composition root: the one folder that sees every layer (ARCHITECTURE.md
// section 3). doc: docs/dev/reference/build.md#running
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define strtok_r strtok_s
#endif

#include "audio/adsp.h"
#include "base/cfg.h"
#include "base/cpu_account.h"
#include "base/folders.h"
#include "base/draw_skip.h"
#include "base/frame_link.h"
#include "base/mem_account.h"
#include "base/prof.h"
#include "bench.h"
#include "base/log.h"
#include "boot/boot.h"
#include "cpucheck.h"
#include "desktop.h"
#include "watchdog.h"
#include "fnprof.h"
#include "frames.h"
#include "fs/save_store.h"
#include "backend/gfx_backends.h"
#include "backend/gfx_overlay.h"
#include "backend/gfx_perf.h"
#include "backend/gfx_upscale.h"
#include "replay/replay.h"
#include "vk/vk_backend.h"
#include "hostfn.h"
#include "ipc/ipc.h"
#include "kernel/kernel.h"
#include "loader/npdm.h"
#include "memory/mem.h"
#include "nvn/nvn_front.h"
#include "nvn/nvn_probe.h"
#include "override/overrides.h"
#include "input/input.h"
#include "platform/platform.h"
#include "services/aud_server.h"
#include "services/services.h"
#include "ui/ui_main.h"
#include "ui/ui_render.h"
#include "video/image_pool.h"
#include "video/video.h"

int selftest_main(const char *only);   // runtime/tests/selftest.c

static Folders g_folders;   // where the run is: a checkout, an installation (base/folders.h)
#if defined(_WIN32)
#define SYSTEM_FOLDERS "not under Program Files"
#else
#define SYSTEM_FOLDERS "under your home folder, not a system folder such as /opt or /usr"
#endif

// An installation's data folder made and written to before anything else is: one that cannot be fails the start
// with what to do (exit 5, build.md#running). doc: docs/dev/reference/install-folders.md#a-folder-that-cannot-be-written
static int data_writable(void) {
    if (g_folders.situation != FOLDERS_INSTALLED && g_folders.situation != FOLDERS_LAUNCHER) return 1;
    char why[128];
    if (folders_writable(g_folders.data, why, sizeof why)) return 1;
    if (g_folders.situation == FOLDERS_LAUNCHER)
        fprintf(stderr,
                "mtf-recomp: the folder " FOLDERS_DATA_ENV " names, %s, cannot be used: %s. Set " FOLDERS_DATA_ENV
                " to a folder your user may write to, or give your user write access to this one.\n",
                g_folders.data, why);
    else
        fprintf(stderr,
                "mtf-recomp: the installation's folder, %s, cannot be used: %s. Install the game in a folder your user "
                "may write to (" SYSTEM_FOLDERS "), give your user write access to this one, or set " FOLDERS_DATA_ENV
                " to a folder the game may write to.\n",
                g_folders.data, why);
    return 0;
}

// --folders: where this run would read and write, one "name value" line each, for an installer and the tests.
static void print_folders(void) {
    char settings[1200], shaders[4096];
    cfg_settings_path(cfg_main(), settings, sizeof settings);
    printf("situation %s\nprogram %s\ndata %s\nroot %s\nsettings %s\n", folders_name(g_folders.situation),
           g_folders.program, g_folders.data, g_folders.root, settings);
    static const char *const KEYS[] = {"game-dir", "save-dir", "config-dir", "log-dir", "vk-shaders", "vk-cache-dir",
                                       "vk-pipeline-states", "font-dir", "shot-dir", "amiibo-dir", "capture-dir",
                                       "shader-dir", "gpu", "vk-translate"};
    folders_expand(&g_folders, cfg_str("vk-shaders"), shaders, sizeof shaders);
    for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++)
        printf("%s %s\n", KEYS[i], strcmp(KEYS[i], "vk-shaders") ? cfg_str(KEYS[i]) : shaders);
}

static void on_fatal(const char *msg) {
    rt_say("fatal: %s", msg);
    kern_exit_process(70, "fatal runtime error");
}

static int on_fault_retry(const PlatFault *f) { return mem_fault_retry(f->addr); }

static void write_calls(void) {
    FnProfEntry *e;
    int n = fnprof_entries(&e);
    if (!n) return;
    char path[1200];
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    if (dot) *dot = 0;
    strcat(path, "-calls.tsv");
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "order\taddress\tcount\tfunction\n");
        for (int i = 0; i < n; i++) {
            char where[96];
            uint64_t start = 0;
            const char *sym = boot_symbol_at(e[i].addr, &start);
            fprintf(f, "%d\t%s\t%llu\t%s\n", i + 1, rt_guest_name(e[i].addr, where, sizeof where),
                    (unsigned long long)e[i].count, sym && start == e[i].addr ? sym : "");
        }
        fclose(f);
        rt_log("boot report: %d functions entered, in first-entry order: %s", n, path);
    }
    free(e);
}

static int g_game;   // the game's boot started: its graphics and frames are reported

static void on_exit_report(int code) {
    rt_log("report: exit code %d", code);
    prof_stop();   // first: the reports below are not the game's time
    kern_svc_report();
    mem_blocks_report();
    ipc_report();
    write_calls();
    if (g_game) {
        ma_report("end");   // before the back end gives its memory back
        ui_stop();          // before the controllers stop: the menu holds them through input's filter
        ca_report();
        nvn_front_report();
        frames_report();
        desktop_report();
        adsp_report();
        video_report();
        input_stop();
        frame_link_finish();
        draw_skip_finish();
        kern_dump_threads();
    }
}

// Each frame the game presents: the watchdog's hang rule (build.md#the-watchdog), then the frame counters and limits.
static void on_present(uint64_t frames, uint64_t display_ns) {
    watchdog_presented();
    frames_on_present(frames, display_ns);
}

// The player closed the window (called on the back end's vk-close thread, vk-backend.md#the-end-of-a-run). As the console's HOME menu does,
// the game is asked to close: with its exit locked (it locks it early and keeps it), message 4, which it answers by
// finishing what it does and unlocking. A thread "close-wait" waits for that answer and then for a save commit under
// way, CLOSE_WAIT_NS in all, says which happened, and ends the run. doc: docs/dev/reference/window.md#closing
#define CLOSE_WAIT_NS 3000000000ull

static void close_wait(void *arg) {
    (void)arg;
    uint64_t t0 = plat_now_ns();
    int asked = applet_exit_request(), unlocked = asked ? applet_exit_wait(CLOSE_WAIT_NS) : 1;
    uint64_t t1 = plat_now_ns(), spent = t1 - t0;
    int commit = save_commit_wait(spent < CLOSE_WAIT_NS ? CLOSE_WAIT_NS - spent : 0);
    uint64_t t2 = plat_now_ns();
    if (!asked) rt_log("close: the game was not asked (its exit not locked, or no message could be queued)");
    else if (unlocked) rt_log("close: the game answered the close request (UnlockExit) after %.0f ms", spent / 1e6);
    else rt_say("close: the game did not answer the close request within %.0f s: the run ends anyway",
                CLOSE_WAIT_NS / 1e9);
    if (commit == 1) rt_log("close: no save commit under way");
    else if (commit == 2) rt_log("close: a save commit under way ended after %.0f ms", (t2 - t1) / 1e6);
    else rt_say("close: a save commit is still under way after %.0f ms: the run ends anyway (the save keeps its last "
                "whole commit, saves.md)", (t2 - t1) / 1e6);
    kern_exit_process(0, "the window was closed");
}

static void on_window_closed(void) {
    static int closing;
    if (__atomic_exchange_n(&closing, 1, __ATOMIC_ACQ_REL)) return;   // one request, one wait
    PlatThread *t = plat_thread_start(close_wait, NULL, 1 << 20, "close-wait");
    if (!t) kern_exit_process(0, "the window was closed");
    plat_thread_detach(t);
}

// The Vulkan back end with the options of the run (vk-backend.md). NULL after saying why.
static const GfxBackend *make_vulkan(const char *run, int prepare_only) {
    static char dirs[4096], dump[1200];
    folders_expand(&g_folders, cfg_str("vk-shaders"), dirs, sizeof dirs);
    snprintf(dump, sizeof dump, "%s", cfg_str("shader-dir"));
    VkConfig c = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), cfg_bool("window"),
                  vk_present_mode_parse(cfg_str("present-mode")), dirs,
                  dump, (int)cfg_int("vk-translate"), cfg_str("vk-cache-dir"), cfg_str("shots"), cfg_str("shot-dir"),
                  run, g_folders.root, on_window_closed, (uint64_t)cfg_int("vk-trace"), cfg_bool("vk-serial"),
                  cfg_str("vk-skip"), cfg_str("vk-trace-pixel"), cfg_str("vk-pools"), cfg_bool("fullscreen"), !prepare_only,
                  (uint32_t)cfg_int("vk-first-submit-draws"), prepare_only};
    char why[512];
    const GfxBackend *b = vk_backend_make(&c, why, sizeof why);
    if (!b) rt_say("--gpu vulkan: %s", why);
    return b;
}

// The game's input, elapsed time and first present all start after the device's list is ready.
// Leave the window with the presenter: closing it cancels boot without opening a save.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
static int prepare_graphics(VkPreparation *result) {
    if (!cfg_bool("vk-prewarm") && !cfg_bool("vk-shader-preload")) return 1;
    VkPreparation p;
    uint64_t begin = plat_now_ns(), next = begin + 350000000, report = begin + 1000000000;
    int window = cfg_bool("window"), visible = 0;
    unsigned percent = 0;
    while (!vk_backend_prepared(&p)) {
        uint64_t now = plat_now_ns();
        if (now >= next) {
            uint64_t total = p.listed + p.motion_total + p.programs;
            uint64_t done = p.processed + p.motion_done + p.programs_done;
            unsigned progress = total ? (unsigned)(100 * done / total) : 100;
            if (p.shaders_total) {
                unsigned shaders = (unsigned)(100 * p.shaders_done / p.shaders_total);
                if (progress > shaders) progress = shaders;
            } else if (p.loading || !total) progress = 0;
            if (progress > percent) percent = progress < 100 ? progress : 99;
            if (window) {
                window = ui_preparing(vk_overlay(), percent);
                if (window) {
                    visible = 1;
                    if (!vk_backend_prepare_window(1)) break;
                }
            }
            if (now >= report) {
                if (result) rt_say("mtf-graphics-progress %u", percent);
                rt_log("vk prewarm: %u%%, %llu/%llu listed, %llu/%llu motion, %llu/%llu pack jobs, %llu/%llu programs",
                       percent,
                       (unsigned long long)p.processed, (unsigned long long)p.listed,
                       (unsigned long long)p.motion_done, (unsigned long long)p.motion_total,
                       (unsigned long long)p.shaders_done, (unsigned long long)p.shaders_total,
                       (unsigned long long)p.programs_done, (unsigned long long)p.programs);
                report = now + 1000000000;
            }
            next = now + 50000000;
        }
        plat_sleep_ns(5000000);
    }
    if (visible) {
        int open = vk_backend_prepare_window(0);
        vk_overlay()->show(NULL);
        if (!open) {
            rt_log("vk prewarm: window closed, cancelling startup");
            return 0;
        }
    }
    if (result) *result = p;
    rt_log("vk prewarm: startup wait %.1f ms, processed %llu/%llu listed, %llu/%llu motion, %llu/%llu pack jobs "
           "and %llu/%llu programs (%llu skipped, %llu failed)",
           (plat_now_ns() - begin) / 1e6, (unsigned long long)p.processed, (unsigned long long)p.listed,
           (unsigned long long)p.motion_done, (unsigned long long)p.motion_total,
           (unsigned long long)p.shaders_done, (unsigned long long)p.shaders_total,
           (unsigned long long)p.programs_done, (unsigned long long)p.programs,
           (unsigned long long)p.programs_skipped, (unsigned long long)p.programs_failed);
    return 1;
}

// The installer's child uses the same Vulkan device selection, shaders and cache as boot. This path
// never asks for game glue, mounts a save, opens a window or probes optional vendor downloads.
// doc: docs/dev/reference/setup-steps.md#graphics-preparation
static int prepare_installation(const char *name) {
    const GfxBackend *b = make_vulkan(name, 1);
    if (!b) return 2;
    VkPreparation p = {0};
    int ready = prepare_graphics(&p);
    b->finish();
    const char *path = vk_backend_saved_cache();
    if (!ready || !path) {
        rt_say("--prepare-graphics: the driver cache was not saved, check the log and the cache folder");
        return 5;
    }
    // The file name uses hex digits and ASCII punctuation, independent of the player's folder names.
    const char *file = strrchr(path, '/');
    rt_say("mtf-graphics-result {\"cache\":\"%s\",\"loaded\":%llu,\"refused\":%llu,\"listed\":%llu,\"processed\":%llu,"
           "\"shipped\":%llu,\"made\":%llu,\"compute\":%llu,\"missing\":%llu,\"unsupported\":%llu,\"failed\":%llu,"
           "\"motion\":%llu,\"motion_failed\":%llu,\"extra_failed\":%llu,\"programs\":%llu,\"programs_done\":%llu,"
           "\"programs_failed\":%llu,\"programs_skipped\":%llu,\"libraries\":%llu}",
           file ? file + 1 : path, (unsigned long long)(p.shaders_done - p.refused), (unsigned long long)p.refused,
           (unsigned long long)p.listed, (unsigned long long)p.processed, (unsigned long long)p.shipped,
           (unsigned long long)p.made, (unsigned long long)p.compute, (unsigned long long)p.missing,
           (unsigned long long)p.unsupported, (unsigned long long)p.failed, (unsigned long long)p.motion_done,
           (unsigned long long)p.motion_failed, (unsigned long long)p.extra_failed, (unsigned long long)p.programs,
           (unsigned long long)p.programs_done, (unsigned long long)p.programs_failed, (unsigned long long)p.programs_skipped,
           (unsigned long long)p.libraries);
    return 0;
}

// The graphics back end of --gpu, wrapped by the capture decorator when --capture asks for frames.
static int choose_gpu(const char *run) {
    const GfxBackend *b = &gfx_null_backend;
    if (!strcmp(cfg_str("gpu"), "vulkan")) {
        if (!(b = make_vulkan(run, 0))) return 0;
        if (!prepare_graphics(NULL)) { b->finish(); return -1; }
    } else if (strcmp(cfg_str("gpu"), "null")) {
        rt_say("--gpu %s: this build has null and vulkan (docs/dev/reference/gfx-backend.md)", cfg_str("gpu"));
        return 0;
    }
    uint64_t frames = (uint64_t)cfg_int("capture");
    if (frames) {
        char path[1200];
        plat_mkdir_p(cfg_str("capture-dir"));
        snprintf(path, sizeof path, "%s/%s.nvncap", cfg_str("capture-dir"), run);
        b = gfx_capture_wrap(b, path, frames);
    }
    gfx_backend_set(b);
    if (!strcmp(cfg_str("gpu"), "vulkan")) {
        gfx_perf_set(vk_perf());         // the performance monitor's GPU numbers
        gfx_upscale_set(vk_upscale());   // the settings menu's upscaling engines
    }
    if (!strcmp(cfg_str("gpu"), "vulkan") && cfg_bool("window")) {
        gfx_overlay_set(vk_overlay());   // the settings menu's
        desktop_start();                 // the pointer and the display while the window is open (window.md)
    }
    rt_log("gpu: %s back end%s", b->name, frames ? " (captured)" : "");
    return 1;
}

static void restart_exit(void) { kern_exit_process(0, "restarted from the settings menu"); }

// The settings menu over the game (ui.md), with what its About page shows.
static void start_menu(int argc, char **argv, const char *game_version) {
    UiStart s = {.argc = argc, .argv = argv, .exit_run = restart_exit};
    UiAbout *a = &s.about;
    snprintf(a->version, sizeof a->version, "mtf-recomp v2, %s build, game %s", MTF_BUILD, game_version);
    vk_ctx_device_text(a->gpu, sizeof a->gpu, a->driver, sizeof a->driver);
    plat_cpu_name(a->cpu, sizeof a->cpu);
    snprintf(a->data_dir, sizeof a->data_dir, "%s", cfg_str("save-dir"));
    cfg_settings_path(cfg_main(), a->settings, sizeof a->settings);
    ui_start(&s);
}

static void usage(void) {
    printf("usage: mtf-recomp [--selftest[=NAME]] [--OPTION VALUE ...]\n"
           "  Boots Mario Tennis Fever from build/game/<version> (tools/prepare/extract.py and setup.py prepare it).\n"
           "  --selftest       runs the runtime's own tests (no game needed); --selftest=NAME runs one\n"
           "  --bench-romfs    measures RomFS reads of the archive 42 on the prepared copy (no boot)\n"
           "  --prepare-graphics  prepares Vulkan pipelines for this device and writes the driver cache (no boot)\n"
           "  --list-controllers  prints the controllers connected now, one line each, for a launcher (no boot)\n"
           "  --ui-render=DIR  draws the settings menu's pages on the CPU into DIR as PNGs (no boot; ui.md)\n"
           "  --folders        prints where this run reads and writes (install-folders.md; no boot, no log)\n"
           "  --nvn-probe[=DIR]  runs the game's NVN driver to write its tables, procs.tsv and devinfo.tsv, into DIR\n"
           "                   (default <game-dir>/nvn) and exits: 0 written, 70 failed (nvn-objects.md#the-probe)\n"
           "  --help           this text\n"
           "Options (each also an environment variable):\n");
    cfg_print_help();
}

int mtf_main(int argc, char **argv) {
    const char *selftest = NULL;
    int bench = 0, devices = 0, controllers = 0, folders = 0, prepare = 0;
    const char *ui_render = NULL, *nvn_probe = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            folders_find(&g_folders);
            cfg_init(argc, argv, &g_folders);
            usage();
            return 0;
        }
        if (!strcmp(argv[i], "--selftest")) selftest = "";
        else if (!strncmp(argv[i], "--selftest=", 11)) selftest = argv[i] + 11;
        else if (!strcmp(argv[i], "--bench-romfs")) bench = 1;
        else if (!strcmp(argv[i], "--vk-devices")) devices = 1;
        else if (!strcmp(argv[i], "--prepare-graphics")) prepare = 1;
        else if (!strcmp(argv[i], "--list-controllers")) controllers = 1;
        else if (!strcmp(argv[i], "--folders")) folders = 1;
        else if (!strncmp(argv[i], "--ui-render=", 12)) ui_render = argv[i] + 12;
        else if (!strcmp(argv[i], "--nvn-probe")) nvn_probe = "";
        else if (!strncmp(argv[i], "--nvn-probe=", 12)) nvn_probe = argv[i] + 12;
        else if (cfg_is_option(argv[i])) {
            i += cfg_option_words(argv[i], i + 1 < argc ? argv[i + 1] : NULL) - 1;   // its value, if it takes one
        } else {
            fprintf(stderr, "mtf-recomp: unknown argument %s (--help lists them)\n", argv[i]);
            return 2;
        }
    }
    folders_find(&g_folders);
    cfg_init(argc, argv, &g_folders);
    if (!data_writable()) return 5;
    if (folders) {
        print_folders();
        return 0;
    }
    char name[128];
    time_t now = time(NULL);
    struct tm tmv;
#if defined(_WIN32)
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    snprintf(name, sizeof name, "%s-%04d%02d%02d-%02d%02d%02d-%s-%u",
             selftest ? "selftest" : nvn_probe ? "nvn-probe" : prepare ? "graphics" : "boot",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, MTF_BUILD,
             plat_process_id());
    if (!log_open(cfg_str("log-dir"), name)) {
        fprintf(stderr, "mtf-recomp: cannot write the log in %s\n", cfg_str("log-dir"));
        return 2;
    }
    rt_say("mtf-recomp %s build (x86-64-v%d; this CPU x86-64-v%d), log %s", MTF_BUILD, MTF_CPU_LEVEL,
           cpu_level(), log_path());
    // The modules' part of the settings first (their appliers, their copies, their checks), so the file's values are
    // checked and reach the copies. doc: docs/dev/reference/settings.md#appliers-and-capabilities
    input_settings();
    kern_ipc_settings();
    nvn_pace_settings();
    draw_skip_settings();
    vk_present_settings();
    vk_live_settings();
    ui_settings();
    desktop_settings();
    // The player's settings file, once its warnings can go to the log; the self-tests never read the developer's
    // own (their stores are their own). doc: docs/dev/reference/settings.md#where-the-file-is
    if (prepare) {
        cfg_set("window", "0", "--prepare-graphics");
        cfg_set("upscaler", "game", "--prepare-graphics");
        cfg_set("vk-translate", "0", "--prepare-graphics");
        cfg_set("vk-prewarm", "1", "--prepare-graphics");
        cfg_set("vk-prewarm-shipped", "1", "--prepare-graphics");
        cfg_set("vk-shader-preload", "1", "--prepare-graphics");
    } else if (!selftest && !ui_render) cfg_settings_load();   // the docs' pictures show the defaults
    cfg_log();
    folders_log(&g_folders);
    rt_log("host: mtf_main at %p", (void *)mtf_main);   // where the host image landed (crash reports give host pcs)
    int dpi_v2, utf8;   // docs/dev/reference/window.md#the-manifest
    if (plat_manifest_in_effect(&dpi_v2, &utf8))
        rt_log("host: the manifest made the process %sper-monitor DPI aware (v2), its code page %s", dpi_v2 ? "" : "NOT ",
               utf8 ? "UTF-8" : "NOT UTF-8");
    // A window opened from now on takes the focus or not (window.md#the-focus): the player's yes, automated runs' no
    plat_window_focus_on_open(cfg_bool("window-focus"));
    plat_sleep_precise(cfg_bool("precise-wait"));   // the frame-pacing waits (kernel.md#sleeping-until-a-deadline)
    rt_set_fatal_hook(on_fatal);
    plat_fault_hooks(on_fault_retry, kern_fault_crash);
    kern_set_exit_hook(on_exit_report);
    watchdog_start((uint64_t)cfg_int("timeout"), (uint64_t)cfg_int("hang"));
    if (cfg_bool("fnprof")) fnprof_enable();
    if (selftest) {
        int r = selftest_main(selftest);   // returns only when no test ran
        log_flush();
        return r;
    }
    if (bench) {
        char dir[1100];
        snprintf(dir, sizeof dir, "%s/romfs", cfg_str("game-dir"));
        int r = bench_romfs(dir, "42");
        log_flush();
        return r;
    }
    if (prepare) {
        int rc = prepare_installation(name);
        log_flush();
        return rc;
    }
    if (devices) {
        char why[512];
        int n = vk_backend_list_devices(why, sizeof why);
        if (n < 0) rt_say("--vk-devices: %s", why);
        log_flush();
        return n < 0 ? 2 : 0;
    }
    if (ui_render) {   // ui.md#the-cpu-rasteriser
        char why[256], empty[1200];
        snprintf(empty, sizeof empty, "%s/no-amiibo", ui_render);   // the pictures name none of the developer's
        cfg_set("amiibo-dir", empty, "--ui-render");
        int n = ui_render_pages(ui_render, why, sizeof why);
        if (n < 0) rt_say("--ui-render: %s", why);
        else rt_say("--ui-render: %d pictures in %s", n, ui_render);
        log_flush();
        return n < 0 ? 2 : 0;
    }
    if (controllers) {   // input.md#for-a-launcher
        int r = input_list_controllers(stdout);
        log_flush();
        return r;
    }
    if (cfg_str("replay")[0]) {   // a capture through Vulkan, without the game (replay.md)
        gfx_host_set(replay_host());
        const GfxBackend *b = make_vulkan(name, 0);
        if (!b) {
            log_flush();
            return 2;
        }
        // paced at the capture's 60 Hz display times, but present-mode immediate plays as fast as the back end goes
        if (!prepare_graphics(NULL)) {
            b->finish();
            log_flush();
            return 0;
        }
        ReplayOptions o = {(uint64_t)cfg_int("frames"), vk_present_mode_parse(cfg_str("present-mode")) != VK_PM_IMMEDIATE};
        ReplayStats st;
        char why[512];
        int r = replay_run(cfg_str("replay"), b, &o, &st, why, sizeof why);
        if (r) rt_say("--replay: %s", why);
        else rt_say("replay: %llu frames in %.2f s (%.1f fps)", (unsigned long long)st.frames, st.seconds,
                    st.seconds > 0 ? st.frames / st.seconds : 0.0);
        log_flush();
        return r;
    }
    if (!input_check_options()) {   // two players naming one controller: refused before anything starts
        log_flush();
        return 2;
    }
    const GameGlue *g = game_glue();
    if (!g) {
        rt_say("this is the no-game build (tools/build/build.py --no-game): only --selftest runs");
        log_flush();
        return 2;
    }
    // Reserve the fixed guest addresses before Vulkan and optional SDKs allocate their own address ranges.
    // Both the game and the NVN probe enter boot_run with this reservation. The self-tests use their own.
    // doc: docs/dev/reference/loader.md#boot-sequence
    if (!mem_init(g->lo, g->hi)) {
        rt_say("boot: the guest address space cannot be reserved");
        log_flush();
        return 2;
    }
    char game_dir[1100];
    snprintf(game_dir, sizeof game_dir, "%s", cfg_str("game-dir"));
    rt_say("boot: game %s from %s", g->version, game_dir);
    // The NVN tables' probe: the modules and the driver's code only, before the front end that needs its tables
    // (nvn-objects.md#the-probe); exits 0 or 70
    if (nvn_probe) nvn_probe_main(g, game_dir, nvn_probe);
    char npdm[1200], names[64][9];
    snprintf(npdm, sizeof npdm, "%s/exefs/main.npdm", game_dir);
    int nsac = npdm_services(npdm, names, 64);
    if (nsac >= 0) {
        sm_set_access((const char (*)[9])names, nsac);
        rt_log("boot: the NPDM allows %d services", nsac);
    }
    ipc_init();
    int gpu = choose_gpu(name);
    if (gpu <= 0) {
        log_flush();
        return gpu < 0 ? 0 : 2;
    }
    if (cfg_bool("frame-link")) {
        char path[1400];
        snprintf(path, sizeof path, "%s", log_path());
        char *ext = strrchr(path, '.');
        if (ext) *ext = 0;
        strcat(path, "-frame-link.tsv");
        if (!frame_link_start(fopen(path, "w"), plat_now_ns))
            rt_say("frame-link: could not start the trace; check memory and the log folder %s", path);
    }
    sdk_overrides_register();
    adsp_register();
    video_register();
    vpool_set_write_hook(nvn_host_wrote);   // decoded pictures: the graphics back end refreshes what a pool holds
    audsrv_register();
    input_start();
    start_menu(argc, argv, g->version);
    nvn_front_register();
    nvn_set_present_hook(on_present);
    frames_start();
    g_game = 1;
    ca_namer(kern_thread_label);
    prof_namer(kern_thread_label);
    prof_start();   // docs/dev/reference/profiler.md
    ma_start((int)cfg_int("mem-report"));
    boot_game(g, game_dir);
}
