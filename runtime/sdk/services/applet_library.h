// am's library applets: the objects an application uses to run one (nn::am::service::ILibraryAppletCreator and the
// ILibraryAppletAccessor it hands out, with their storages), and the seam each applet this host has plugs into: a
// row of applet_library.c's table and a file. doc: docs/dev/reference/services.md#library-applets
#pragma once
#include <stdint.h>

#include "services.h"

typedef struct LibApplet LibApplet;

// One kind of library applet. `run` is called on a thread of its own when the application starts the applet and
// returns when the applet ends: the value GetResult answers. 0 is a normal end, whatever the player chose (the
// applet's answer is in the storage it pushed); nn::applet::JoinLibraryApplet (sdk+0x1c8560) reads am's 128-22 and
// 128-24 as canceled and other failures as abnormal, which the applets this host has never end with.
typedef struct {
    uint32_t id;           // the AppletId the SDK sends to CreateLibraryApplet
    const char *name;
    uint32_t (*run)(LibApplet *a);
} LibAppletKind;

// For an applet's run (its own thread):
// The next storage the application pushed (PushInData), in order: its bytes (up to cap) and its size; 0 when none is
// left.
int lib_applet_pop_in(LibApplet *a, void *out, uint64_t cap, uint64_t *size);
void lib_applet_push_out(LibApplet *a, const void *data, uint64_t size);   // a storage for PopOutData
// The application closed the applet while it runs (it never does on the SDK's own path, which waits for the end
// first): the applet ends at once.
int lib_applet_exit_requested(LibApplet *a);

// The applets this host has (one file each).
extern const LibAppletKind APPLET_ERROR, APPLET_ERROR_SYSTEM;
// With texts (assets/strings keys) it shows them, without (NULL) the code.
void applet_show_error(LibApplet *a, uint32_t result, const char *title_key, const char *body_key);
extern const LibAppletKind APPLET_CONTROLLER;   // applet_controller.c: the controller applet (hid's)

// IApplicationProxy 11 GetLibraryAppletCreator's object.
IpcObject *library_applet_creator_new(void);
