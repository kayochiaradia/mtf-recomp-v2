// The menu's controls (see ui_input.h). doc: docs/dev/reference/ui.md#input
//
// Keyboard: arrows move and change, Enter (or Space) selects, Esc goes back and closes, Backspace puts the row back to
// the game's default, R restores the tab, Q / E or Tab (Shift+Tab) change tabs, F1 closes. Controllers (the Switch's
// buttons, as the face-buttons setting maps them): the d-pad or the left stick, A, B, X default, Y restore the tab,
// L / ZL and R / ZR change tabs, Plus and Minus together close. Mouse: pointing focuses, a click selects (on a value's
// arrows: steps it; on the value: lists its values), dragging moves a slider, the wheel scrolls, the right button goes
// back.
#include "ui_input.h"

#include <string.h>

#include "input/pad.h"

#define REPEAT_FIRST_NS 380000000ull
#define REPEAT_NS 90000000ull
#define STICK_ON (PAD_STICK_MAX / 2)

enum { DIR_UP, DIR_DOWN, DIR_LEFT, DIR_RIGHT };

static void push(UiAct *out, int *n, int cap, UiActKind k, int arg, int arg2) {
    if (*n < cap) out[(*n)++] = (UiAct){k, arg, arg2};
}

// The directions held: arrows, d-pads, left sticks past half.
static unsigned dirs(const UiDevices *d) {
    unsigned m = 0;
    m |= (d->key[PLAT_KEY_UP] ? 1u : 0) << DIR_UP | (d->key[PLAT_KEY_DOWN] ? 1u : 0) << DIR_DOWN;
    m |= (d->key[PLAT_KEY_LEFT] ? 1u : 0) << DIR_LEFT | (d->key[PLAT_KEY_RIGHT] ? 1u : 0) << DIR_RIGHT;
    for (int i = 0; i < UI_PADS; i++) {
        const UiPad *p = &d->pad[i];
        if (!p->connected) continue;
        m |= ((p->buttons & PAD_UP) || p->ly > STICK_ON ? 1u : 0) << DIR_UP;
        m |= ((p->buttons & PAD_DOWN) || p->ly < -STICK_ON ? 1u : 0) << DIR_DOWN;
        m |= ((p->buttons & PAD_LEFT) || p->lx < -STICK_ON ? 1u : 0) << DIR_LEFT;
        m |= ((p->buttons & PAD_RIGHT) || p->lx > STICK_ON ? 1u : 0) << DIR_RIGHT;
    }
    return m;
}

// The controller the keyboard plays as: its keys reach the menu by themselves (keys), so its buttons are not read again.
static int is_keyboard(const UiPad *p) { return p->family && !strcmp(p->family, PAD_FAMILY_KEYBOARD); }

void ui_input_reset(UiInput *in, const UiDevices *now) {
    in->last = *now;
    in->last.mouse.wheel = 0;
    memset(in->repeat_at, 0, sizeof in->repeat_at);
    in->dragging = -1;
    in->used = UI_USED_KEYBOARD;
    for (int i = 0; i < UI_PADS; i++)
        if (now->pad[i].connected && now->pad[i].buttons && !is_keyboard(&now->pad[i])) in->used = UI_USED_PAD, in->pad_family = now->pad[i].family;
    in->started = 1;
}

// Which device was used last: a key, the mouse, or a controller whose buttons changed.
static void note_used(UiInput *in, const UiDevices *now) {
    for (int k = 1; k < PLAT_KEY_COUNT; k++)
        if (now->key[k] && !in->last.key[k]) in->used = UI_USED_KEYBOARD;
    if (now->mouse.x != in->last.mouse.x || now->mouse.y != in->last.mouse.y || now->mouse.buttons)
        if (now->mouse.inside) in->used = UI_USED_MOUSE;
    for (int i = 0; i < UI_PADS; i++) {
        const UiPad *p = &now->pad[i];
        if (p->connected && !is_keyboard(p) && (p->buttons & ~in->last.pad[i].buttons))
            in->used = UI_USED_PAD, in->pad_family = p->family;
    }
}

static void directions(UiInput *in, const UiDevices *now, uint64_t t, UiAct *out, int *n, int cap) {
    static const UiActKind ACT[4] = {UI_ACT_UP, UI_ACT_DOWN, UI_ACT_LEFT, UI_ACT_RIGHT};
    unsigned held = dirs(now), was = dirs(&in->last);
    for (int k = 0; k < 4; k++) {
        if (!(held >> k & 1)) {
            in->repeat_at[k] = 0;
            continue;
        }
        if (!(was >> k & 1)) push(out, n, cap, ACT[k], 0, 0), in->repeat_at[k] = t + REPEAT_FIRST_NS;
        else if (in->repeat_at[k] && t >= in->repeat_at[k]) push(out, n, cap, ACT[k], 0, 0), in->repeat_at[k] = t + REPEAT_NS;
    }
}

static void keys(const UiInput *in, const UiMenu *m, const UiDevices *now, UiAct *out, int *n, int cap) {
#define PRESS(k) (now->key[k] && !in->last.key[k])
    // The next key pressed is the button's (Esc cancels; F1 is the menu's, F10 the performance monitor's).
    if (m->dialog == UI_DLG_KEY) {
        for (int k = 1; k < PLAT_KEY_COUNT; k++)
            if (PRESS(k) && k != PLAT_KEY_F1 && k != PLAT_KEY_F10)
                push(out, n, cap, k == PLAT_KEY_ESCAPE ? UI_ACT_BACK : UI_ACT_KEY, k, 0);
        return;
    }
    if (m->dialog == UI_DLG_BUTTON) {   // a gamepad's button is asked for: the keyboard only cancels
        if (PRESS(PLAT_KEY_ESCAPE)) push(out, n, cap, UI_ACT_BACK, 0, 0);
        return;
    }
    int shift = now->key[PLAT_KEY_LSHIFT] || now->key[PLAT_KEY_RSHIFT];
    if (PRESS(PLAT_KEY_ENTER) || PRESS(PLAT_KEY_SPACE)) push(out, n, cap, UI_ACT_ACCEPT, 0, 0);
    if (PRESS(PLAT_KEY_ESCAPE)) push(out, n, cap, UI_ACT_BACK, 0, 0);
    if (PRESS(PLAT_KEY_F1)) push(out, n, cap, UI_ACT_CLOSE, 0, 0);
    if (PRESS(PLAT_KEY_BACKSPACE)) push(out, n, cap, UI_ACT_DEFAULT, 0, 0);
    if (PRESS(PLAT_KEY_R)) push(out, n, cap, UI_ACT_RESTORE_TAB, 0, 0);
    if (PRESS(PLAT_KEY_Q) || (PRESS(PLAT_KEY_TAB) && shift)) push(out, n, cap, UI_ACT_TAB_PREV, 0, 0);
    if (PRESS(PLAT_KEY_E) || (PRESS(PLAT_KEY_TAB) && !shift)) push(out, n, cap, UI_ACT_TAB_NEXT, 0, 0);
#undef PRESS
}

// The first gamepad button pressed is the answer, whichever it is (the keyboard's own controller is not a gamepad).
static void captured(const UiInput *in, const UiDevices *now, UiAct *out, int *n, int cap) {
    for (int i = 0; i < UI_PADS; i++) {
        const UiPad *p = &now->pad[i], *was = &in->last.pad[i];
        if (!p->connected || is_keyboard(p)) continue;
        uint64_t down = p->buttons & ~(was->connected ? was->buttons : 0) & 0xffff;
        if (!down) continue;
        push(out, n, cap, UI_ACT_BUTTON, __builtin_ctzll(down), 0);
        return;
    }
}

static void pads(const UiInput *in, const UiMenu *m, const UiDevices *now, UiAct *out, int *n, int cap) {
    uint64_t down = 0, both = PAD_PLUS | PAD_MINUS;
    for (int i = 0; i < UI_PADS; i++) {
        if (!now->pad[i].connected || is_keyboard(&now->pad[i])) continue;
        uint64_t held = now->pad[i].buttons, was = in->last.pad[i].connected ? in->last.pad[i].buttons : 0;
        if ((held & both) == both && (was & both) != both) {
            push(out, n, cap, UI_ACT_CLOSE, 0, 0);
            return;
        }
        down |= held & ~was;
    }
    if (down & PAD_A) push(out, n, cap, UI_ACT_ACCEPT, 0, 0);
    if (down & PAD_B) push(out, n, cap, UI_ACT_BACK, 0, 0);
    if (m->dialog) return;
    if (down & PAD_X) push(out, n, cap, UI_ACT_DEFAULT, 0, 0);
    if (down & PAD_Y) push(out, n, cap, UI_ACT_RESTORE_TAB, 0, 0);
    if (down & (PAD_L | PAD_ZL)) push(out, n, cap, UI_ACT_TAB_PREV, 0, 0);
    if (down & (PAD_R | PAD_ZR)) push(out, n, cap, UI_ACT_TAB_NEXT, 0, 0);
}

static const UiHit *hit_at(const UiMenu *m, float x, float y, int prefer_parts) {
    const UiHit *found = NULL;
    for (int i = 0; i < m->nhits; i++) {
        const UiHit *h = &m->hits[i];
        if (x < h->x || y < h->y || x >= h->x + h->w || y >= h->y + h->h) continue;
        if (!found || (prefer_parts && h->kind != UI_HIT_ITEM)) found = h;
    }
    return found;
}

static int slider_at(const UiHit *h, float x) {
    float k = h->w > 0 ? (x - h->x) / h->w : 0;
    return (int)((k < 0 ? 0 : k > 1 ? 1 : k) * 1000.0f + 0.5f);
}

static void mouse(UiInput *in, const UiMenu *m, const UiDevices *now, UiAct *out, int *n, int cap) {
    const PlatMouse *ms = &now->mouse, *was = &in->last.mouse;
    if (!ms->inside || now->scale <= 0) {
        in->dragging = -1;
        return;
    }
    float x = ((float)ms->x - now->ox) / now->scale, y = ((float)ms->y - now->oy) / now->scale;
    const UiHit *h = hit_at(m, x, y, 1);
    int pressed = (ms->buttons & 1) && !(was->buttons & 1), moved = ms->x != was->x || ms->y != was->y;
    if (ms->wheel) push(out, n, cap, UI_ACT_SCROLL, ms->wheel, 0);
    if ((ms->buttons & 2) && !(was->buttons & 2)) push(out, n, cap, UI_ACT_BACK, 0, 0);
    if (!(ms->buttons & 1)) in->dragging = -1;
    if (in->dragging >= 0 && moved) {
        for (int i = 0; i < m->nhits; i++)
            if (m->hits[i].kind == UI_HIT_SLIDER && m->hits[i].arg == in->dragging)
                push(out, n, cap, UI_ACT_SLIDE, in->dragging, slider_at(&m->hits[i], x));
        return;
    }
    if (!h) return;
    if (moved && !pressed && h->kind == UI_HIT_OPTION) push(out, n, cap, UI_ACT_OPTION_POINT, h->arg, 0);
    else if (moved && !pressed && h->kind <= UI_HIT_SLIDER) push(out, n, cap, UI_ACT_POINT, h->arg, 0);
    if (!pressed) return;
    switch (h->kind) {
    case UI_HIT_ITEM: push(out, n, cap, UI_ACT_CLICK, h->arg, 0); break;
    case UI_HIT_LEFT: push(out, n, cap, UI_ACT_CLICK, h->arg, -1); break;
    case UI_HIT_RIGHT: push(out, n, cap, UI_ACT_CLICK, h->arg, 1); break;
    case UI_HIT_SLIDER:
        in->dragging = h->arg;
        push(out, n, cap, UI_ACT_SLIDE, h->arg, slider_at(h, x));
        break;
    case UI_HIT_TAB: push(out, n, cap, UI_ACT_TAB, h->arg, 0); break;
    case UI_HIT_OPTION: push(out, n, cap, UI_ACT_OPTION, h->arg, 0); break;
    case UI_HIT_ANSWER: push(out, n, cap, UI_ACT_ANSWER, h->arg, 0); break;
    default: push(out, n, cap, UI_ACT_BACK, 0, 0); break;
    }
}

int ui_input_frame(UiInput *in, const UiMenu *m, const UiDevices *now, uint64_t now_ns, UiAct *out, int cap) {
    int n = 0;
    if (!in->started) ui_input_reset(in, now);
    note_used(in, now);
    keys(in, m, now, out, &n, cap);
    if (m->dialog == UI_DLG_BUTTON) captured(in, now, out, &n, cap);
    else pads(in, m, now, out, &n, cap);
    if (m->dialog != UI_DLG_KEY && m->dialog != UI_DLG_BUTTON) directions(in, now, now_ns, out, &n, cap);
    mouse(in, m, now, out, &n, cap);
    in->last = *now;
    in->last.mouse.wheel = 0;
    return n;
}
