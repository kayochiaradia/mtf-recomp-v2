// Window events can deliver both edges between two HID samples. Keep a press until one sample
// sees it, independently of the current state used by the menu. One keyboard feeds the sampler.
// doc: docs/dev/reference/input.md#the-keyboard
#include "platform.h"

enum { HELD = 1, PRESSED = 2 };
static unsigned char keys[PLAT_KEY_COUNT];
static uint64_t session = 1;
static PlatMutex observer_lock;
static void (*observer)(void *, PlatKey);
static void *context;

int plat_key_down(PlatKey k) {
    return k > PLAT_KEY_NONE && k < PLAT_KEY_COUNT && (__atomic_load_n(&keys[k], __ATOMIC_RELAXED) & HELD);
}

void plat_key_observe(void (*fn)(void *, PlatKey), void *ctx) {
    plat_mutex_lock(&observer_lock);
    observer = fn;
    context = ctx;
    plat_mutex_unlock(&observer_lock);
}

void plat_key_set(PlatKey k, int down) {
    if (k <= PLAT_KEY_NONE || k >= PLAT_KEY_COUNT) return;
    if (!down) {
        __atomic_fetch_and(&keys[k], PRESSED, __ATOMIC_RELAXED);
        return;
    }
    unsigned char state = __atomic_load_n(&keys[k], __ATOMIC_RELAXED);
    do {
        if (state & HELD) return;   // repeat
    } while (!__atomic_compare_exchange_n(&keys[k], &state, HELD | PRESSED, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    plat_mutex_lock(&observer_lock);
    if (observer) observer(context, k);
    plat_mutex_unlock(&observer_lock);
}

void plat_keys_sample(uint8_t down[PLAT_KEY_COUNT]) {
    // Consume once per key, even when the same key maps to several controls.
    for (int k = 0; k < PLAT_KEY_COUNT; k++) {
        unsigned char state = __atomic_load_n(&keys[k], __ATOMIC_RELAXED);
        if (state & PRESSED) state = __atomic_fetch_and(&keys[k], HELD, __ATOMIC_RELAXED);
        down[k] = state != 0;
    }
}

void plat_keys_release(void) {
    for (int k = 0; k < PLAT_KEY_COUNT; k++) __atomic_store_n(&keys[k], 0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&session, 1, __ATOMIC_RELEASE);
}

uint64_t plat_input_session(void) {
    return plat_input_focused() ? __atomic_load_n(&session, __ATOMIC_ACQUIRE) : 0;
}
