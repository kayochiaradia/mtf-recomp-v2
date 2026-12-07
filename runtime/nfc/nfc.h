// The NFC readers' tag source: what is held to a reader. The default source holds nothing; the virtual source holds
// the amiibo the player pointed at. The nfp service reads the source through nfc_held() and is told of changes through
// a listener, so it has one code path whatever the source. The same functions are what a menu or launcher calls.
// doc: docs/dev/reference/amiibo.md#the-tag-source
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "amiibo_dump.h"

// A source of tags. held() fills *out and returns 1 while a tag is held to the reader, 0 when none is.
typedef struct NfcSource NfcSource;
struct NfcSource {
    const char *name;
    int (*held)(const NfcSource *self, AmiiboTag *out);
};
extern const NfcSource NFC_SOURCE_NONE;   // nothing is ever presented: the default

// The active source (never NULL). nfc_use_source(NULL) goes back to NFC_SOURCE_NONE. A change is announced to the
// listeners. The virtual source below installs itself with nfc_present and leaves with nfc_remove.
const NfcSource *nfc_source(void);
void nfc_use_source(const NfcSource *s);
int nfc_held(AmiiboTag *out);

// ---- the virtual amiibo
// Holds the amiibo in the dump at `path` (a path as given, else a file name inside the amiibo folder). 1 on success;
// 0 with a sentence in why. A tag already held is removed first (the listeners see the removal, then the new tag).
int nfc_present(const char *path, char *why, size_t why_cap);
int nfc_present_tag(const AmiiboTag *tag);   // the same from a parsed tag (self-tests)
void nfc_remove(void);                       // the held amiibo leaves the reader
// The registered owner a figure gets when the player or a menu registers it: nickname for the held amiibo's record.
// 1 on success, 0 when nothing is held or the record cannot be written.
int nfc_register_held(const char *nickname);

// What the amiibo folder (option amiibo-dir) holds: every file of a dump's size that parses. Returns how many were
// found (at most cap are written).
typedef struct {
    char file[260];
    char uid[AMIIBO_UID_LEN * 2 + 1];
    AmiiboModel model;
} NfcAmiiboInfo;
int nfc_list(NfcAmiiboInfo *out, int cap);

// ---- listeners (an Observer): called on the thread that changed the source, or on the watcher's
typedef void (*NfcListener)(void *ctx);
int nfc_listen(NfcListener fn, void *ctx);   // an id, or -1 when the table is full
void nfc_unlisten(int id);                   // returns when no call to the listener is in progress

// ---- the development trigger: while someone is searching (nfc_watch(1) .. nfc_watch(0)), the option `amiibo` is
// presented once, and the file <amiibo-dir>/present.txt is read every 200 ms: its first line is a file name to present,
// or `remove`. A change of that line is applied; the same line is not applied twice.
void nfc_watch(int on);
