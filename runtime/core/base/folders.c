// Where a run's files are (folders.h): the checkout, the installation or the RecompLauncher's data folder, decided
// from the executable's folder and the environment only, so the self-tests can decide for made-up folders.
// doc: docs/dev/reference/install-folders.md
#include "folders.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "log.h"
#include "platform/platform.h"

// file: the marker must be a file; else anything by that name counts (ARCHITECTURE.md, as the checkout's search
// always counted it)
static int has(const char *dir, const char *name, int file) {
    char p[FOLDERS_PATH + 64];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    return file ? plat_path_kind(p) == 1 : plat_file_exists(p);
}

// dir without its last part; 0 when it has none
static int up(char *dir) {
    char *slash = strrchr(dir, '/'), *bslash = strrchr(dir, '\\');
    if (bslash > slash) slash = bslash;
    if (!slash) return 0;
    *slash = 0;
    return 1;
}

void folders_decide(const char *exe_dir, const char *launcher_data, Folders *out) {
    memset(out, 0, sizeof *out);
    snprintf(out->program, sizeof out->program, "%s", exe_dir ? exe_dir : "");
    if (exe_dir && has(exe_dir, FOLDERS_MARKER, 1)) {
        snprintf(out->root, sizeof out->root, "%s", exe_dir);
        if (launcher_data && *launcher_data) {
            out->situation = FOLDERS_LAUNCHER;
            snprintf(out->data, sizeof out->data, "%s", launcher_data);
            // "D:/data/" and "D:/data" are one folder; a root ("/", "C:/") keeps its separator
            for (size_t n = strlen(out->data); n > 1 && (out->data[n - 1] == '/' || out->data[n - 1] == '\\') &&
                                               out->data[n - 2] != ':';
                 n--)
                out->data[n - 1] = 0;
        } else {
            out->situation = FOLDERS_INSTALLED;
            // A double-click after --prepare has no launcher environment. A directory alone may just be
            // a cache from an earlier failed boot. Follow the same installation as Setup --status: a finished one
            // first, then one that was started (a repair removes ready.json before it rewrites the game).
            // doc: docs/dev/reference/install-folders.md#which-data-folder
            int nested = 0;
            if (!has(exe_dir, "game/ready.json", 1))
                nested = has(exe_dir, "recompdata/game/ready.json", 1) ||
                         (!has(exe_dir, "game/setup-state.json", 1) &&
                          has(exe_dir, "recompdata/game/setup-state.json", 1));
            snprintf(out->data, sizeof out->data, "%s%s", exe_dir, nested ? "/recompdata" : "");
        }
        return;
    }
    if (exe_dir) {   // the checkout: the search main.c made before installations, unchanged
        char d[FOLDERS_PATH];
        snprintf(d, sizeof d, "%s", exe_dir);
        for (int i = 0; i < FOLDERS_UP; i++) {
            if (has(d, FOLDERS_CHECKOUT_FILE, 0)) {
                out->situation = FOLDERS_CHECKOUT;
                snprintf(out->root, sizeof out->root, "%s", d);
                return;
            }
            if (!up(d)) break;
        }
    }
    out->situation = FOLDERS_NONE;
    snprintf(out->root, sizeof out->root, ".");
}

void folders_find(Folders *out) {
    char exe[FOLDERS_PATH];
    folders_decide(plat_exe_dir(exe, sizeof exe) ? exe : NULL, getenv(FOLDERS_DATA_ENV), out);
}

const char *folders_name(FolderSituation s) {
    switch (s) {
    case FOLDERS_CHECKOUT: return "checkout";
    case FOLDERS_INSTALLED: return "installed";
    case FOLDERS_LAUNCHER: return "installed, RecompLauncher's data";
    default: return "none";
    }
}

int folders_writable(const char *dir, char *why, size_t cap) {
    if (!plat_mkdir_p(dir)) {
        snprintf(why, cap, "the folder cannot be made");
        return 0;
    }
    char probe[FOLDERS_PATH + 64];
    snprintf(probe, sizeof probe, "%s/.mtf-recomp-write-test", dir);
    if (!plat_file_write(probe, "ok\n", 3)) {
        snprintf(why, cap, "a file cannot be written in it");
        return 0;
    }
    if (!plat_file_delete(probe)) {
        snprintf(why, cap, "a file written in it cannot be deleted");
        return 0;
    }
    return 1;
}

void folders_expand(const Folders *f, const char *in, char *out, size_t cap) {
    out[0] = 0;
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", in);
    for (char *save = NULL, *d = strtok_r(buf, ";", &save); d; d = strtok_r(NULL, ";", &save)) {
        size_t n = strlen(out);
        if (n >= cap) break;
        snprintf(out + n, cap - n, "%s%s%s%s", n ? ";" : "", d[0] == '@' ? f->root : "", d[0] == '@' ? "/" : "",
                 d[0] == '@' ? d + 1 : d);
    }
}

void folders_log(const Folders *f) {
    switch (f->situation) {
    case FOLDERS_CHECKOUT:
        rt_log("folders: a checkout (%s above the program): %s", FOLDERS_CHECKOUT_FILE, f->root);
        break;
    case FOLDERS_INSTALLED:
    case FOLDERS_LAUNCHER:
        rt_log("folders: %s (%s beside the program %s): written under %s%s", folders_name(f->situation),
               FOLDERS_MARKER, f->program, f->data, f->situation == FOLDERS_LAUNCHER ? " (" FOLDERS_DATA_ENV ")" : "");
        break;
    default:
        rt_say("folders: neither an installation (no %s beside the program %s) nor a checkout (no %s above it): "
               "the folders are under the current folder; run the program of an installation or a checkout's "
               "build/bin/avx2/",
               FOLDERS_MARKER, f->program[0] ? f->program : "(unknown)", FOLDERS_CHECKOUT_FILE);
    }
    char settings[1200], shaders[4096];
    cfg_settings_path(cfg_main(), settings, sizeof settings);
    folders_expand(f, cfg_str("vk-shaders"), shaders, sizeof shaders);
    rt_log("folders: game %s, save %s, settings %s, logs %s, shaders %s, pipeline cache %s", cfg_str("game-dir"),
           cfg_str("save-dir"), settings, cfg_str("log-dir"), shaders, cfg_str("vk-cache-dir"));
}
