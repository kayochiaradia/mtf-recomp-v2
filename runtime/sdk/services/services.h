// The system services this host implements, one file each. doc: docs/dev/reference/services.md
#pragma once
#include "base/result.h"
#include "ipc/ipc.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

// sm (sm.c): the process's service access list from its NPDM (each name up to 8 characters, '*' a wildcard at the end)
void sm_set_access(const char (*names)[9], int n);
IpcObject *sm_root(void);

IpcObject *bsd_u_new(void);
IpcObject *nifm_u_new(void);
IpcObject *ldn_u_new(void);
IpcObject *ngc_u_new(void);
IpcObject *ntc_new(void);
IpcObject *sfdnsres_new(void);
IpcObject *ssl_new(void);
IpcObject *acc_u0_new(void);    // account.c
IpcObject *aoc_u_new(void);     // aoc.c
IpcObject *aud_u_new(void);     // aud.c
IpcObject *auddmg_u_new(void);  // auddmg.c
// aud.c, for the self-tests: an interface (0 renderer manager, 1 renderer, 2 audio device) over a server object
IpcObject *aud_object_new(int which, uint64_t obj);
IpcObject *am_storage_new(const void *data, uint64_t size);   // applet_storage.c: an applet storage holding a copy
// applet_storage.c: a storage's bytes (up to cap of them) and its size, for the library applet that receives it; 0
// when o is not a storage
int am_storage_read(IpcObject *o, void *out, uint64_t cap, uint64_t *size);

// system_settings.c: the console's system settings (switchbrew's Language numbering)
#define SETTINGS_LANGUAGE_COUNT 18
int settings_language(void);                 // the system language's number (option `language`)
int settings_language_index(const char *code);   // a LanguageCode string's number, -1 when the console has none
int settings_language_from_tag(const char *tag); // a BCP 47 tag's nearest console language, -1 when none
int settings_title_language(int system);      // the closest language the game has to a console language, by number
uint64_t settings_language_code(int index);  // the LanguageCode: the string in a u64, zero-padded

// account_store.c: the console's one user account, made at the first run and kept in <save-dir>/account/
#define ACCOUNT_PROFILE_SIZE 0x38   // nn::account::ProfileBase: Uid, last edit (POSIX time), nickname (0x20)
typedef struct {
    uint8_t uid[16];
    uint8_t profile[ACCOUNT_PROFILE_SIZE];
} AccountUser;
const AccountUser *account_user(void);
// The user's profile image (a 256x256 baseline JPEG): <save-dir>/account/image.jpg, written with a plain one when
// there is none; the bytes stay valid for the run. account_store.c, doc: saves.md#the-users-profile-image
const uint8_t *account_image(uint64_t *size);
int account_is_user(const uint8_t uid[16]);   // 1 for the user's Uid (never for the zero Uid)
IpcObject *fsp_srv_new(void);   // fsp_srv.c
// QueryPointerBufferSize on every fsp-srv session. The SDK's fs client sends each path as a pointer (X) buffer of
// 0x301 bytes and refuses a request whose X buffers, each rounded up to 16 bytes, do not fit (2011-0141, sdk+0xc7038):
// RenameFile's two paths need 0x620. The console's size was not measured; 0x800 is the smallest power of two that
// holds every request this SDK sends (an assumption: docs/dev/reference/services.md#fsp-srv).
#define FSP_POINTER_BUFFER 0x800
typedef struct SaveFs SaveFs;
IpcObject *fsp_save_fs_new(SaveFs *s);   // fsp_fs.c: an IFileSystem over an open save (takes it)
IpcObject *ldr_ro_new(void);    // ldr_ro.c
IpcObject *lm_new(void);        // lm.c
IpcObject *applet_oe_new(void); // applet.c
// applet.c: the application's focus (AppletFocusState: 1 in focus, 2 out of focus while a library applet it started
// is in front, 3 in the background while the HOME menu is; libnx applet.h, switchbrew). Two things move it: the
// settings menu, which stands for HOME (applet_focus_menu), and a library applet in front (applet_focus_library_applet,
// applet_library.c); the focus is 3 while the menu is open, else 2 while an applet is in front, else 1. A change queues
// message 15 (FocusStateChanged) and signals the message event, as AM does; GetCurrentFocusState then answers it.
// doc: docs/dev/reference/ui.md#pause
void applet_focus_menu(int open);
void applet_focus_library_applet(int in_front);
int applet_focus(void);
// What the application asked of its focus handling (ISelfController 13 SetFocusHandlingMode's three flags, 16
// SetOutOfFocusSuspendingEnabled); 0 before it asked.
int applet_focus_handling(uint8_t mode[3], uint8_t *suspending);
// applet.c: the player closed the window (app/main.c, docs/dev/reference/window.md#closing). With the application's
// exit locked (LockExit), the close becomes message 4 (ExitRequest) for it to answer, as the console's HOME menu asks:
// 1 when queued, 0 when the exit is not locked (the run may end at once). applet_exit_wait: 1 once the application
// unlocked it (UnlockExit, its answer), 0 after ns.
int applet_exit_request(void);
int applet_exit_wait(uint64_t ns);
// A LAN or local wireless session is active. The settings menu opens without taking focus so the host
// keeps a session's game running. doc: docs/dev/reference/ui.md#pause
int services_net_session_active(void);
IpcObject *hid_new(void);       // hid.c
IpcObject *friend_u_new(void);  // friends.c
IpcObject *pctl_new(void);      // pctl.c
IpcObject *nfp_user_new(void);  // nfp.c
// nfp.c, for the self-tests: where the NFC readers come from, a function giving the style an npad shows (0: no
// controller); NULL restores hid's (runtime/input/npad.c)
void nfp_set_npad_source(uint32_t (*style)(uint32_t npad_id));
IpcObject *prepo_u_new(void);   // prepo.c
// prepo.c, for the self-tests: reports accepted since the start, and the event id of the last one
uint64_t prepo_saved_count(void);
const char *prepo_last_event(void);
IpcObject *csrng_new(void);     // csrng.c
IpcObject *ectx_aw_new(void);   // ectx.c
uint64_t ectx_completed_count(void);   // ectx.c, for the self-tests: contexts completed since the start
IpcObject *nsd_u_new(void);     // nsd.c
IpcObject *set_new(void);       // set.c
IpcObject *time_u_new(void);    // time.c
IpcObject *pl_u_new(void);      // pl.c
