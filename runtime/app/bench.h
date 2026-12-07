// The --bench-romfs mode (bench.c). doc: docs/dev/reference/archive-42.md#measurements
#pragma once

// Opens the RomFS image of romfs_dir and measures reads of its file `file`; the process's exit code.
int bench_romfs(const char *romfs_dir, const char *file);
