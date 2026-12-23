// What the runtime records in the game's command buffers in a picture wider than 16:9: a full-screen movie in the middle
// 16:9 between black bars, and the words of a banner in their own proportions over its full-width strip. The generated
// code calls these (recomp/versions.py MOVIE_DRAW_SITES, BANNER_TEXT_SITES).
// doc: docs/dev/reference/vi.md#wide-pictures
#include <string.h>

#include "base/picture_shape.h"
#include "nvn_cmdbuf.h"
#include "nvn_ids.h"

enum { ALL_CHANNELS = 0xF, CALLER_SAVED = 19 };   // x0-x18: what a call may change

static __thread uint64_t t_movie;   // the command buffer of the movie this thread is drawing, 0: none

static void viewport(Cpu *c, uint64_t cmdbuf, uint32_t x, uint32_t width, uint32_t height) {
    c->x[0] = cmdbuf, c->x[1] = x, c->x[2] = 0, c->x[3] = width, c->x[4] = height;
    nvn_cmd_record(c, NVN_ID_nvnCommandBufferSetViewport);
}

// The middle 16:9 (after the bars, when asked) or the whole picture, from the next draw on.
static void record(Cpu *c, uint64_t cmdbuf, int middle, int bars) {
    static const float BLACK[4] = {0, 0, 0, 1};
    uint32_t width, height;
    if (!picture_shape_wide(&width, &height)) return;
    uint64_t kept[CALLER_SAVED], lr = c->x[30];
    memcpy(kept, c->x, sizeof kept);
    if (bars) {
        c->x[0] = cmdbuf, c->x[1] = 0, c->x[2] = (uint64_t)(uintptr_t)BLACK, c->x[3] = ALL_CHANNELS;
        nvn_cmd_record(c, NVN_ID_nvnCommandBufferClearColor);
    }
    uint32_t part = middle ? height * 16 / 9 : width;
    viewport(c, cmdbuf, (width - part) / 2, part, height);
    memcpy(c->x, kept, sizeof kept);
    c->x[30] = lr;
}

// The movie is drawn over the whole target and nothing else fills it: its sides are cleared here.
void nvn_movie_begin(Cpu *c, uint64_t cmdbuf) {
    t_movie = cmdbuf;
    record(c, cmdbuf, 1, 1);
}

void nvn_movie_end(Cpu *c) {
    if (t_movie) record(c, t_movie, 0, 0);
    t_movie = 0;
}

// Around every text pane of the 2D; only a banner's layer is drawn over the whole picture.
void nvn_banner_text(Cpu *c, uint64_t cmdbuf, int drawn) {
    if (picture_shape_banner()) record(c, cmdbuf, !drawn, 0);
}
