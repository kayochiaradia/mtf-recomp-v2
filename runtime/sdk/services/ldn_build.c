// See ldn_build.h. doc: docs/dev/reference/network.md#the-build-check
#include "ldn_build.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "applet_controller.h"
#include "base/log.h"
#include "base/version.h"

static const uint8_t MARK[4] = {'M', 'T', 'F', 'v'};
_Static_assert(sizeof MARK + LDN_BUILD_TEXT - 1 == LDN_BUILD_TAG, "the version fills the tag");

void ldn_build_stamp(uint8_t tag[LDN_BUILD_TAG]) {
    memset(tag, 0, LDN_BUILD_TAG);
    memcpy(tag, MARK, sizeof MARK);
    const char *mine = rt_version();
    size_t n = strlen(mine);
    memcpy(tag + sizeof MARK, mine, n < LDN_BUILD_TEXT ? n : LDN_BUILD_TEXT - 1);
}

static int written(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '+';
}

void ldn_build_take(uint8_t tag[LDN_BUILD_TAG], char version[LDN_BUILD_TEXT]) {
    memset(version, 0, LDN_BUILD_TEXT);
    if (memcmp(tag, MARK, sizeof MARK)) return;   // the console's own bytes, if any: left as they are
    memcpy(version, tag + sizeof MARK, LDN_BUILD_TEXT - 1);
    memset(tag, 0, LDN_BUILD_TAG);
    for (const char *p = version; *p; p++)
        if (!written(*p)) { version[0] = 0; return; }
}

// What a tag can hold of this build's version is what is compared.
int ldn_build_same(const char *theirs) { return !strncmp(theirs, rt_version(), LDN_BUILD_TEXT - 1); }

int ldn_build_later(const char *theirs) {
    const char *mine = rt_version();
    for (int i = 0; i < 3; i++) {
        char *a, *b;
        unsigned long t = strtoul(theirs, &a, 10), m = strtoul(mine, &b, 10);
        if (t != m) return t > m;
        if (*a != '.' || *b != '.') break;
        theirs = a + 1, mine = b + 1;
    }
    return 0;
}

void ldn_build_tell(const char *theirs, int hosting) {
    rt_say("ldn: %s: this PC runs mtf-recomp %s, the other %s", hosting ? "a player was turned away" : "the room was not joined",
           rt_version(), *theirs ? theirs : "a build from before the version check");
    if (!applet_show_notice("ui.room.version.title", hosting ? "ui.room.version.host" : "ui.room.version.join",
                            *theirs ? theirs : "?"))
        rt_log("ldn: no screen to tell the player on");
}
