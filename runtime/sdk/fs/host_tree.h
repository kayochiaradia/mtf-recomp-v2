// Host folder trees, for the save data store. Each returns 1 on success, 0 on failure.
// doc: docs/dev/reference/saves.md#the-store-on-the-host
#pragma once

int host_tree_copy(const char *from, const char *to);   // a new folder `to` holding copies of what `from` holds
int host_tree_equal(const char *a, const char *b);      // the same names, kinds and bytes (0 also when unreadable)
int host_tree_clear(const char *path);                  // deletes what the folder holds; the folder stays
int host_tree_remove(const char *path);                 // the folder and what it holds
