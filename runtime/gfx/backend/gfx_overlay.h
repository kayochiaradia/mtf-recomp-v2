// The overlay: a list of triangles a back end draws over the final picture at the window's resolution, after the
// game's picture is scaled into the window and before it is shown. The settings menu (runtime/ui) makes the lists; a
// back end implements GfxOverlay (the Strategy pattern): Vulkan draws them (gfx/vk/vk_overlay.c), the null overlay
// ignores them. Nothing here knows Vulkan or the menu. doc: docs/dev/reference/ui.md#the-overlay-interface
#pragma once
#include <stddef.h>
#include <stdint.h>

// A vertex in window pixels (0,0 the top-left corner of the window), its texture coordinates (0..1 of the command's
// texture) and its colour, the bytes R, G, B, A in memory order (sRGB-encoded, straight alpha). Colours are blended
// as stored: src * a + dst * (1 - a), the way a browser blends sRGB values.
typedef struct {
    float x, y, u, v;
    uint32_t rgba;
} OvVertex;

// The textures a command samples: the glyph atlas (one channel: coverage, used as alpha of the vertex colour) or the
// image sheet (RGBA, multiplied by the vertex colour).
typedef enum { OV_TEX_ATLAS, OV_TEX_IMAGE, OV_TEXTURES } OvTex;

// A draw: `count` indices from `first`, clipped to the pixel rectangle x0 <= x < x1, y0 <= y < y1.
typedef struct {
    uint32_t first, count;
    int32_t clip[4];
    uint32_t tex;   // OvTex
} OvCmd;

// A texture the lists sample: w x h pixels of `bpp` bytes (1 or 4), rows tightly packed. Rows are written in bands of
// OV_BAND rows; band_version[b] is the version that last wrote band b and `version` the newest. A reader that has
// uploaded everything up to version v copies the bands whose version is above v. Written pixels never change again
// (an atlas only adds glyphs) until `epoch` changes, which means: everything again.
enum { OV_BAND = 16 };
typedef struct {
    uint32_t w, h, bpp;
    const uint8_t *pixels;
    uint64_t version, epoch;
    const uint64_t *band_version;   // h / OV_BAND entries
} OvTexture;

// One picture of the overlay, laid out for a window of w x h pixels (a back end showing it on another size scales it).
typedef struct {
    uint32_t w, h;
    const OvVertex *v;
    const uint32_t *idx;
    const OvCmd *cmd;
    uint32_t nv, ni, ncmd;
    const OvTexture *tex[OV_TEXTURES];
} OvList;

// What an overlay did, for the end-of-run log: `checks` counts the present path's looks at the mailbox (one atomic
// load each: the whole cost of a closed menu), `drawn` the pictures it drew over, `lists` the lists it was handed,
// `uploads` / `upload_bytes` the texture bands it copied to the GPU, `allocs` the allocations it made for them.
typedef struct {
    uint64_t checks, drawn, lists, hides, uploads, upload_bytes, allocs;
} OvStats;

typedef struct GfxOverlay {
    const char *name;
    // From now on every picture shown gets `list` drawn over it; NULL: nothing. The overlay copies what it needs
    // before returning (the vertices, the indices, the commands, the texture bands newer than what it uploaded): the
    // caller may change or free its list at once. Never blocks on the picture being shown.
    void (*show)(const OvList *list);
    // The window's size in pixels now; 0 when there is no window.
    int (*target)(uint32_t *w, uint32_t *h);
    void (*stats)(OvStats *out);
} GfxOverlay;

extern const GfxOverlay gfx_null_overlay;   // ignores every list; target 0
// The overlay of the run: the null one until the composition root sets the back end's.
const GfxOverlay *gfx_overlay(void);
void gfx_overlay_set(const GfxOverlay *o);

// ---- a mailbox of three list copies (for implementations): the producer's show copies into its own copy and swaps
// it with the middle one; the consumer takes the middle one when it is newer. Neither side ever waits.
typedef struct {
    OvList list;
    OvVertex *v;
    uint32_t *idx;
    OvCmd *cmd;
    uint32_t cap_v, cap_i, cap_c;
    int hidden;                      // a show(NULL)
    // the texture bands copied with this list: for texture t, rows [band_y0[t], band_y1[t]) of `bands[t]`
    uint8_t *bands[OV_TEXTURES];
    uint64_t bands_cap[OV_TEXTURES];
    uint32_t band_y0[OV_TEXTURES], band_y1[OV_TEXTURES], tex_w[OV_TEXTURES], tex_h[OV_TEXTURES], tex_bpp[OV_TEXTURES];
    uint64_t tex_version[OV_TEXTURES], tex_epoch[OV_TEXTURES];
} OvCopy;
typedef struct {
    OvCopy copy[3];
    int producer, consumer;          // each side's own copy
    int middle;                      // atomic: the third copy's index, | OV_FRESH when the producer swapped it in
    uint64_t uploaded[OV_TEXTURES];  // atomic: the version of each texture the consumer has on the GPU
    uint64_t uploaded_epoch[OV_TEXTURES];
    uint64_t allocs, lists, hides;
} OvMailbox;
enum { OV_FRESH = 4 };
// Producer: copies list (NULL: hidden) into the producer's copy, with the texture bands the consumer has not uploaded
// yet, and publishes it.
void ov_mailbox_put(OvMailbox *m, const OvList *list);
// Consumer: the newest copy (its own until the next call), or NULL when nothing new came since the last call.
OvCopy *ov_mailbox_take(OvMailbox *m);
// Consumer: texture t is on the GPU up to `version` of `epoch`.
void ov_mailbox_uploaded(OvMailbox *m, int t, uint64_t version, uint64_t epoch);
void ov_mailbox_free(OvMailbox *m);
