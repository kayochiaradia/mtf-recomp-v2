// The view tests use the synthetic capture writer and shaders of test_vk.c.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
#pragma once

enum { V_SCENE = 10, V_ALIAS, V_POST, V_WINDOW, V_Z0, V_Z1, V_SHADOW, V_COMPOSITE_PROGRAM = 20, V_COMPOSITE_FS = 104 };
int st_vk_view_capture(const char *path, const char *dir, int copy);
