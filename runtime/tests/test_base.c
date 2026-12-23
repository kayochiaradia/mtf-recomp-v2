// Self-tests of the base pieces: SHA-256, the tick counter's rate, svcSleepThread. doc: docs/dev/reference/kernel.md#self-tests
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/png.h"
#include "base/sha256.h"
#include "platform/platform.h"
#include "selftest.h"

static void t_sha256(Cpu *c) {
    (void)c;
    static const uint8_t abc[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
                                    0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    static const uint8_t empty[32] = {0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
                                      0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55};
    uint8_t h[32];
    sha256("abc", 3, h);
    CHECK(!memcmp(h, abc, 32));
    sha256("", 0, h);
    CHECK(!memcmp(h, empty, 32));
    // a message across several blocks, fed in pieces, equals the one-shot hash
    static uint8_t msg[1000];
    for (int i = 0; i < 1000; i++) msg[i] = (uint8_t)(i * 7);
    uint8_t one[32];
    sha256(msg, sizeof msg, one);
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, msg, 3);
    sha256_update(&s, msg + 3, 61);
    sha256_update(&s, msg + 64, 936);
    sha256_final(&s, h);
    CHECK(!memcmp(h, one, 32));
}

// The counter runs at the Switch 2's 31.25 MHz (cpu.h RT_TICK_HZ): over a sleep, ticks x 32 ns is the time passed.
static void t_ticks(Cpu *c) {
    (void)c;
    uint64_t t0 = rt_ticks(), n0 = plat_now_ns();
    plat_sleep_ns(50000000);
    uint64_t t1 = rt_ticks(), n1 = plat_now_ns();
    double ratio = (double)(t1 - t0) * RT_TICK_NS / (double)(n1 - n0);
    CHECK(ratio > 0.99 && ratio < 1.01);
    CHECK(t1 > t0);
}

static void t_sleep(Cpu *c) {
    uint64_t n0 = plat_now_ns();
    // svcSleepThread returns nothing: x0 keeps the argument, as on the console
    CHECK_EQ(st_svc(c, 0x0B, 1, (uint64_t)2000000), 2000000);   // 2 ms
    CHECK(plat_now_ns() - n0 >= 2000000);
    CHECK_EQ(st_svc(c, 0x0B, 1, (uint64_t)0), 0);                // yield without migration
    CHECK_EQ(st_svc(c, 0x0B, 1, (uint64_t)-1), (uint64_t)-1);    // yield with migration
}

// The command line: one rule for how many words an option takes (cfg_init and app/main.c's check both use it).
static void t_cfg_words(Cpu *c) {
    (void)c;
    CHECK_EQ(cfg_option_words("--vk-validation", "--shots"), 1);   // a boolean alone
    CHECK_EQ(cfg_option_words("--vk-validation", "0"), 2);         // a boolean with its 0/1
    CHECK_EQ(cfg_option_words("--vk-validation", NULL), 1);
    CHECK_EQ(cfg_option_words("--shots", "300,600"), 2);
    CHECK_EQ(cfg_option_words("--shots=300", "x"), 1);
    CHECK_EQ(cfg_option_words("--no-such-option", "x"), 0);
    CHECK_EQ(cfg_option_words("game", NULL), 0);
}

// A PNG of stored blocks: the signature, the IHDR size and the IEND trailer are where a reader looks for them.
static void t_png(Cpu *c) {
    (void)c;
    char dir[1000], path[1100];
    CHECK(st_folder("png", dir, sizeof dir) && plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/t.png", dir);
    static uint8_t rgb[70000 * 3];   // more than one stored block (65535 bytes)
    for (size_t i = 0; i < sizeof rgb; i++) rgb[i] = (uint8_t)(i * 7);
    CHECK(png_write_rgb(path, rgb, 700, 100, 700 * 3));
    uint64_t n = 0;
    uint8_t *f = plat_file_read(path, &n);
    CHECK(f && n > sizeof rgb);
    if (f) {
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
        CHECK(!memcmp(f, sig, 8));
        CHECK(!memcmp(f + 12, "IHDR", 4));
        CHECK_EQ((uint32_t)f[16] << 24 | (uint32_t)f[17] << 16 | (uint32_t)f[18] << 8 | f[19], 700);
        CHECK(!memcmp(f + n - 8, "IEND", 4));
    }
    free(f);
}

// The shared/exclusive lock (the pipeline cache's: vk-pipelines.md#saved-during-the-run): an exclusive try fails while
// another thread holds it shared and succeeds once it let go; a background thread holds it shared like any other.
typedef struct { PlatRwLock *l; int held, release; } RwCtx;
static void rw_holder(void *arg) {
    RwCtx *x = arg;
    plat_thread_background();
    plat_rw_lock_shared(x->l);
    __atomic_store_n(&x->held, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&x->release, __ATOMIC_ACQUIRE)) plat_sleep_ns(1000000);
    plat_rw_unlock_shared(x->l);
}

static void t_rwlock(Cpu *c) {
    (void)c;
    CHECK(plat_power_full());
    static PlatRwLock l;   // zero: ready
    plat_rw_lock_shared(&l);
    CHECK(!plat_rw_trylock(&l));
    plat_rw_unlock_shared(&l);
    CHECK(plat_rw_trylock(&l));
    plat_rw_unlock(&l);
    RwCtx x = {&l, 0, 0};
    PlatThread *t = plat_thread_start(rw_holder, &x, 0, "rw-holder");
    CHECK(t != NULL);
    if (!t) return;
    uint64_t end = plat_now_ns() + 5000000000ull;
    while (!__atomic_load_n(&x.held, __ATOMIC_ACQUIRE) && plat_now_ns() < end) plat_sleep_ns(1000000);
    CHECK(__atomic_load_n(&x.held, __ATOMIC_ACQUIRE));
    CHECK(!plat_rw_trylock(&l));   // shared by the other thread
    plat_rw_lock_shared(&l);       // shared holders do not wait for each other
    plat_rw_unlock_shared(&l);
    __atomic_store_n(&x.release, 1, __ATOMIC_RELEASE);
    plat_thread_join(t);
    CHECK(plat_rw_trylock(&l));
    plat_rw_unlock(&l);
    plat_rw_lock(&l);
    plat_rw_unlock(&l);
}

const SelfTest st_base[] = {
    {"sha256", NULL, t_sha256},
    {"ticks", NULL, t_ticks},
    {"sleep", NULL, t_sleep},
    {"cfg-words", NULL, t_cfg_words},
    {"png", NULL, t_png},
    {"rwlock", NULL, t_rwlock},
    {NULL, NULL, NULL},
};
