// The save the game does not take (NRO+0x92C940, recomp/versions.py SAVE_REFUSED_SITES): the game starts a new one
// without a word and writes over the old. The old one is kept and the player told; the game goes on as it would.
// doc: docs/dev/reference/saves.md#a-save-the-game-cannot-read
#include "base/log.h"
#include "fs/save_store.h"
#include "services/applet_controller.h"

void save_refused(void);   // called by the generated code, on the game's thread, before its next write

void save_refused(void) {
    char where[1400];
    int kept = save_keep_unreadable(where, sizeof where);
    if (kept) rt_say("save: the game cannot read the save (damaged, or of another version) and starts a new one; the old "
                     "one is kept in %s", where);
    else rt_say("save: the game cannot read the save (damaged, or of another version) and starts a new one; no copy of "
                "the old one could be written");
    if (!applet_show_notice("ui.save.refused.title", kept ? "ui.save.refused.body" : "ui.save.refused.lost", where))
        rt_log("save: no screen to tell the player on");
}
