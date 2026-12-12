// The temporal census belongs to the replay recorder. Only CPU observations go to the run's sidecar.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vk_temporal.h"

enum {
    EVENT, FRAME, PASS, DRAW, RECT, SCISSOR, COLORS, COLOR_FMT, DEPTH, DEPTH_FMT, EXTENT, TEST, WRITE, COMPARE,
    CLEAR, RANGE, CLIP, BLEND, PROGRAM, VS, FS, LAST_STAGE, COMPOSITE, VS_BANKS, BANKS, ATTRS, BUILTINS, REASON, BANK_RANGES, RESOURCES, EXACT_BANKS, EXACT_ATTRS, EXACT_BUILTINS, EXACT_REASON, GEOMETRY,
    VB, IB, SAMPLED, BANK, ADDRESS, SIZE, BYTES
};
static const char header[] =
    "event\tframe\tpass\tdraw\trect\tscissor\tcolors\tcolor_fmt\tdepth\tdepth_fmt\textent"
    "\ttest\twrite\tcompare\tclear\trange\tclip\tblend\tprogram\tvs\tfs\tlast_stage\tcomposite"
    "\tvs_banks\tposition_banks\tattributes\tbuiltins\tposition_reason\tposition_ranges\tposition_resources\tposition_exact_banks"
    "\tposition_exact_attributes\tposition_exact_builtins\tposition_exact_reason\tgeometry\tvb\tib\tsampled\tbank\taddress\tsize\tbytes\n";

static FILE *out;
static uint64_t frame, ordinal, last_frame;   // last_frame: the final frame recorded
static int column;
int vk_temporal_active;
uint64_t vk_temporal_first;
typedef struct ShaderFacts {
    struct ShaderFacts *next;
    const VkShader *shader;
    VkPositionFacts inputs;
} ShaderFacts;
static ShaderFacts *cache[256];
static const VkTexView *samples[6 * VK_STAGE_BINDINGS];
static unsigned nsamples;

static void cell(int index, const char *fmt, ...) {
    while (column < index) {
        fputc('\t', out);
        column++;
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out, fmt, ap);
    va_end(ap);
}
static void row(const char *event, uint64_t pass, uint64_t draw) {
    column = 0;
    cell(EVENT, "%s", event);
    cell(FRAME, "%llu", (unsigned long long)frame);
    cell(PASS, "%llu", (unsigned long long)pass);
    cell(DRAW, "%llu", (unsigned long long)draw);
}
static void newline(void) {
    cell(BYTES, "%s", "");
    fputc('\n', out);
}

// Bound ranges above this are not copied (reported unknown): a bone palette or a large block per draw would make
// the file gigabytes in a minute; the camera blocks the census is for are 0x400 bytes (plan 28, stage A).
enum { MAX_BANK_BYTES = 0x2000 };

void vk_temporal_start(const char *run_log, uint64_t first, uint64_t frames) {
    if (!first) return;
    char path[1100];
    size_t n = strlen(run_log);
    if (n <= 4 || n >= 1024 || strcmp(run_log + n - 4, ".log")) {
        rt_say("vk temporal facts: open a run log to record the census");
        return;
    }
    snprintf(path, sizeof path, "%.*s-temporal-facts.tsv", (int)n - 4, run_log);
    out = fopen(path, "wb");
    if (!out) {
        rt_say("vk temporal facts: cannot create %s; check the log folder", path);
        return;
    }
    setvbuf(out, NULL, _IOFBF, 1 << 20);   // a frame is one write, not one per row
    fputs(header, out);
    last_frame = first + (frames ? frames : 1) - 1;
    vk_temporal_first = first;
    frame = 1;
    ordinal = 0;
    vk_temporal_active = first == 1;
}

void vk_temporal_present(const GfxPresent *p) {
    if (vk_temporal_active) {
        row("present", 0, ordinal);
        cell(RECT, "%d,%d,%d,%d", p->crop[0], p->crop[1], p->crop[2], p->crop[3]);
        cell(COLORS, "%u", p->texview);
        newline();
        if (fflush(out) || ferror(out)) {
            rt_say("vk temporal facts: write failed; check free space in the log folder");
            vk_temporal_stop();
            return;
        }
    }
    if (p->frame >= last_frame) {   // the requested frames are recorded: close the file, stop all work
        vk_temporal_stop();
        return;
    }
    frame = p->frame + 1;
    ordinal = 0;
    vk_temporal_active = frame >= vk_temporal_first;
}

static void rect_cell(int col, VkRect2D rect) {
    cell(col, "%d,%d,%u,%u", rect.offset.x, rect.offset.y, rect.extent.width, rect.extent.height);
}
void vk_temporal_clear(uint32_t target, VkClearRect rect, float depth) {
    row("clear", 0, 0);
    rect_cell(RECT, rect.rect);
    cell(DEPTH, "%u", target);
    cell(CLEAR, "%.9g", depth);
    cell(GEOMETRY, "%u,%u", rect.baseArrayLayer, rect.layerCount);
    newline();
}

static VkPositionFacts inputs(const VkShader *s) {
    if (s->tr) s = s->tr;
    unsigned bucket = (unsigned)((uintptr_t)s >> 4) % 256;
    for (ShaderFacts *p = cache[bucket]; p; p = p->next)
        if (p->shader == s) return p->inputs;
    VkPositionFacts value = vk_position_inputs(s);
    ShaderFacts *p = malloc(sizeof *p);
    if (p) {
        *p = (ShaderFacts){cache[bucket], s, value};
        cache[bucket] = p;
    }
    return value;
}

void vk_temporal_bind(void) { nsamples = 0; }
void vk_temporal_sample(const VkTexView *v) {
    if (nsamples < sizeof samples / sizeof *samples) samples[nsamples++] = v;
}
static void surface(int col, const VkTexView *v) {
    if (!v)
        cell(col, "-");
    else
        cell(col, "%llx/%u/%u", (unsigned long long)(uintptr_t)v->tex, v->base_level, v->base_layer);
}

// Bank records carry the bound range even when the host cannot read it. A repeated byte string
// references its previous literal in this frame; the comparison uses a private copy.
typedef struct {
    uint8_t *data;
    size_t size;
    uint64_t frame, draw;
} LastBlock;
static LastBlock blocks[5];
static void bank(uint64_t pass, unsigned slot, int stage, unsigned number, int capture) {
    VkRange g = g_st.ubo[stage][number - 3];
    if (!g.addr || !g.size) return;
    row("bank", pass, ordinal);
    cell(BANK, "%s.c%u", stage == 0 ? "vs" : "fs", number);
    cell(ADDRESS, "%llx", (unsigned long long)g.addr);
    cell(SIZE, "%llu", (unsigned long long)g.size);
    size_t n = stage == 1 && g.size >= 4 ? 4 : (size_t)g.size;
    if (!capture) {
        cell(BYTES, "-");
        newline();
        return;
    }
    if (n > MAX_BANK_BYTES) {
        cell(BYTES, "unknown");
        newline();
        return;
    }
    uint8_t *copy = g.addr <= UINT64_MAX - (n - 1) ? malloc(n) : NULL;
    size_t done = 0;
    while (copy && done < n) {
        uint64_t avail;
        const void *src = gfx_gpu_to_host(g.addr + done, &avail);
        if (!src || !avail) break;
        size_t take = avail < n - done ? (size_t)avail : n - done;
        memcpy(copy + done, src, take);
        done += take;
    }
    LastBlock *last = &blocks[slot];
    if (done != n)
        cell(BYTES, "unknown");
    else if (last->frame == frame && last->size == n && !memcmp(last->data, copy, n))
        cell(BYTES, "@%llu", (unsigned long long)last->draw);
    else {
        static const char hex[] = "0123456789abcdef";
        cell(BYTES, "%s", "");
        char encoded[1024];
        for (size_t i = 0; i < n;) {
            size_t k = 0;
            while (i < n && k < sizeof encoded) {
                unsigned byte = copy[i++];
                encoded[k++] = hex[byte >> 4], encoded[k++] = hex[byte & 15];
            }
            fwrite(encoded, 1, k, out);
        }
        free(last->data);
        *last = (LastBlock){copy, n, frame, ordinal};
        copy = NULL;
    }
    free(copy);
    newline();
}

static void attachments(const VkRec *r, const VkGfxKey *key) {
    for (int i = 0; i < g_st.nrt; i++) {
        cell(COLORS, "%s%u:", i ? "," : "", g_st.rt[i]);
        surface(COLORS, r->color[i]);
    }
    for (int i = 0; i < g_st.nrt; i++)
        cell(COLOR_FMT, "%s%u", i ? "," : "", key->color_fmt[i]);
    cell(DEPTH, "%u", g_st.zt);
    cell(DEPTH_FMT, "%u", key->depth_fmt);
    cell(EXTENT, "%u,%u,%u", r->width, r->height, r->layers);
}
static void draw_state(const VkRec *r, const VkGfxKey *key, const VkShader *fs) {
    for (unsigned i = 0; i < r->nvp; i++) {
        const VkViewport *v = &r->recorded_viewports[i];
        cell(RECT, "%s%.9g,%.9g,%.9g,%.9g", i ? "|" : "", v->x, v->y, v->width, v->height);
    }
    for (unsigned i = 0; i < r->scissor_count; i++) {
        if (i) cell(SCISSOR, "|");
        rect_cell(SCISSOR, r->recorded_scissors[i]);
    }
    attachments(r, key);
    cell(TEST, "%u", vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds));
    cell(WRITE, "%u", vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds));
    cell(COMPARE, "%u", (unsigned)vk_state_compare((int)vk_state_field(VKS_DS_DEPTH_FUNC, g_st.ds)));
    for (unsigned i = 0; i < r->nvp; i++)
        cell(RANGE, "%s%.9g,%.9g", i ? "|" : "", r->recorded_viewports[i].minDepth, r->recorded_viewports[i].maxDepth);
    cell(CLIP, "%s", key->depth_minus_one ? "-w..w" : "0..w");
    uint32_t outputs = fs ? fs->outputs_mask & key->channel_mask : 0;
    unsigned blend = 0;
    for (unsigned i = 0; i < 8; i++)
        if (key->color_fmt[i] && ((outputs >> (i * 4)) & 15)) blend |= key->blend_enable & (1u << i);
    cell(BLEND, "%u", blend);
}
// Each evaluator has four adjacent columns for its masks and reason.
static void position_masks(int column_start, VkPositionInputs inputs) {
    const uint32_t masks[] = {inputs.banks, inputs.attributes, inputs.builtins};
    for (int j = 0; j < 3; j++) {
        if (inputs.reason == POS_OK) cell(column_start + j, "%x", masks[j]);
        else cell(column_start + j, "unknown");
    }
    cell(column_start + 3, "%s", vk_position_reason(inputs.reason));
}
static void draw_inputs(const VkPipe *p, const Draw *d, const VkGfxKey *key, const VkPositionFacts *facts) {
    VkPositionInputs pos = facts->may;
    cell(PROGRAM, "%llx", (unsigned long long)g_st.program);
    cell(VS, "%s", p->stage[0]->key);
    cell(FS, "%s", p->stage[1] ? p->stage[1]->key : "-");
    cell(LAST_STAGE, "%s", p->stage[2] ? "geometry" : p->stage[4] ? "tess-eval" : "vertex");
    cell(COMPOSITE, "%d", p->stage[1] && p->stage[1]->game_composite);
    const VkShader *vs = p->stage[0];
    uint32_t declared = 0;
    int complete = 1;
    for (int i = 0; i < vs->nbind; i++) {
        const VkBinding *b = &vs->bind[i];
        if (b->kind != VKB_UNIFORM_BANK && b->kind != VKB_BANK_WORDS) continue;
        if (b->bank < 32)
            declared |= 1u << b->bank;
        else
            complete = 0;
    }
    if (complete)
        cell(VS_BANKS, "%x", declared);
    else
        cell(VS_BANKS, "unknown");
    position_masks(BANKS, facts->may);
    if (pos.reason == POS_OK) {
        for (unsigned b = 0; b < 32; b++) {
            uint32_t bit = 1u << b;
            if (!(pos.banks & bit)) continue;
            cell(BANK_RANGES, "%sc%u=", pos.banks & (bit - 1) ? "," : "", b);
            if (facts->whole & bit) cell(BANK_RANGES, "*");
            else cell(BANK_RANGES, "%u..%u", facts->first[b], facts->end[b]);
        }
        cell(RESOURCES, "%llx", (unsigned long long)facts->resources);
    } else {
        cell(BANK_RANGES, "unknown");
        cell(RESOURCES, "unknown");
    }
    position_masks(EXACT_BANKS, facts->exact);
    cell(GEOMETRY, "%d,%u,%u,%s", d->mode, d->count, d->instances, d->ind ? "indirect" : "direct");
    uint32_t streams = vk_state_used_streams(key);
    for (unsigned i = 0; i < 16; i++)
        if (streams & (1u << i)) cell(VB, "%u=%llx,", i, (unsigned long long)g_st.vb[i].addr);
    cell(IB, "%llx", (unsigned long long)d->index_addr);
    for (unsigned i = 0; i < nsamples; i++) {
        if (i) cell(SAMPLED, ",");
        surface(SAMPLED, samples[i]);
    }
}

// doc: docs/dev/reference/vk-backend.md#temporal-census
void vk_temporal_draw(const VkRec *r, const VkPipe *p, const VkGfxKey *key, const Draw *d, uint64_t pass) {
    ordinal++;
    VkPositionFacts facts = inputs(p->stage[0]);
    row("draw", pass, ordinal);
    draw_state(r, key, p->stage[1]);
    draw_inputs(p, d, key, &facts);
    newline();
    if (r->depth) {
        const unsigned banks[] = {5, 6, 7, 13};
        for (unsigned i = 0; i < 4; i++) {
            unsigned b = banks[i];
            if (b != 13 || facts.may.reason != POS_OK || (facts.may.banks & (1u << b)))
                bank(pass, i, 0, b, b == 5 || b == 13 || frame - vk_temporal_first < 32);
        }
    }
    const VkShader *fs = p->stage[1];
    for (int i = 0; fs && i < fs->nbind; i++)
        if ((fs->bind[i].kind == VKB_UNIFORM_BANK || fs->bind[i].kind == VKB_BANK_WORDS) && fs->bind[i].bank == 5) {
            bank(pass, 4, 1, 5, 1);
            break;
        }
}

void vk_temporal_stop(void) {
    if (!out) return;
    row("end", 0, 0);
    newline();
    int failed = ferror(out);
    if (fclose(out) || failed) rt_say("vk temporal facts: incomplete census; check free space in the log folder");
    out = NULL;
    for (unsigned i = 0; i < 5; i++) {
        free(blocks[i].data);
        blocks[i] = (LastBlock){0};
    }
    for (unsigned i = 0; i < 256; i++)
        while (cache[i]) {
            ShaderFacts *p = cache[i];
            cache[i] = p->next;
            free(p);
        }
    vk_temporal_active = 0;
    vk_temporal_first = 0;
    nsamples = 0;
}
