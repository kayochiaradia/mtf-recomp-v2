// An id per NVN procedure, in nvn_names.inc's order (the driver's sorted order): what a recorded command names.
#pragma once

enum {
#define NVN_NAME(n, k) NVN_ID_##n,
#include "nvn_names.inc"
#undef NVN_NAME
    NVN_ID_COUNT
};
