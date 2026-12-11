// Where a run's files are: a developer's checkout, an installation, or an installation the RecompLauncher starts with
// a data folder of its own. The one place that tells the three apart (app/main.c asks it once, before the options);
// the settings table holds each situation's folders (cfg_table.toml: default, installed).
// doc: docs/dev/reference/install-folders.md
#pragma once
#include <stddef.h>

// Beside the executable, this file makes its folder an installation (its text says so to a person who finds it). An
// installer writes it; a checkout never has it (build/bin/<variant>/ is not an installation).
#define FOLDERS_MARKER "mtf-recomp-install.txt"
// Set by the RecompLauncher: in an installation, where everything the run writes goes.
#define FOLDERS_DATA_ENV "RECOMPLAUNCHER_DATA"
// A checkout's root: the nearest folder above the executable (FOLDERS_UP levels at most) that holds this file.
#define FOLDERS_CHECKOUT_FILE "ARCHITECTURE.md"
#define FOLDERS_UP 6

typedef enum {
    FOLDERS_CHECKOUT,   // a developer's checkout: the table's defaults, '@' under its root (build/...)
    FOLDERS_INSTALLED,  // FOLDERS_MARKER beside the executable: written under the installation, read beside the program
    FOLDERS_LAUNCHER,   // that, with FOLDERS_DATA_ENV set: written under that folder instead
    FOLDERS_NONE,       // neither: the table's defaults under the current folder, as before installations existed
} FolderSituation;

#define FOLDERS_PATH 1024

typedef struct {
    FolderSituation situation;
    char root[FOLDERS_PATH];      // what a '@' value is relative to: the checkout's root, the program's folder in an
                                  // installation, "." with neither
    char program[FOLDERS_PATH];   // the executable's folder; "" when the platform cannot tell
    char data[FOLDERS_PATH];      // an installation's: the folder everything written goes under; else ""
} Folders;

// The situation of an executable in exe_dir (NULL: unknown) with launcher_data (FOLDERS_DATA_ENV's value; NULL or ""
// when unset); reads only whether FOLDERS_MARKER and FOLDERS_CHECKOUT_FILE are there. The marker wins: an
// installation inside a checkout is an installation.
void folders_decide(const char *exe_dir, const char *launcher_data, Folders *out);
// The running program's: its folder and the environment.
void folders_find(Folders *out);
const char *folders_name(FolderSituation s);   // "checkout", "installed", "installed, RecompLauncher's data", "none"
// Makes dir (and every folder above it that is missing) and writes and deletes a small file in it. 1 when that
// worked; else 0 with why (which step failed).
int folders_writable(const char *dir, char *why, size_t cap);
// A list of folders ("a;b") with each part that starts with '@' made relative to f's root: the form of vk-shaders,
// whose first part the settings store resolves and whose later parts it leaves as they are.
void folders_expand(const Folders *f, const char *in, char *out, size_t cap);
// The run's log lines: the situation, its folders, and the folders the options resolved to.
void folders_log(const Folders *f);
