// The main module's NPDM, read into what the kernel needs. doc: docs/dev/reference/kernel.md#the-process
#pragma once
#include "kernel/kernel.h"

int npdm_read(const char *path, KProcessInfo *out);   // 1 on success; the log says what is missing
// The services the process may connect to (client entries of the NPDM's service access list), at most max; -1 when
// the NPDM has none.
int npdm_services(const char *path, char (*names)[9], int max);
