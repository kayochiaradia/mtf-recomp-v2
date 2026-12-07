// Guest setjmp / longjmp. doc: docs/dev/reference/threads.md#leaving-guest-code
//
// Adapted from mkw-recomp runtime/cpu/sjlj.c @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c) 2026
// Adrià): a function that calls setjmp runs its body through rt_sj_owner, which records a host setjmp point; the
// SDK's own longjmp, lifted, restores the guest registers and branches to setjmp's return address; rt_dispatch cannot
// find a function there and asks rt_sj_resume, which jumps back into the owner whose range holds the address. Changed:
// the compiler's __builtin_setjmp (platform/plat_jmp.h) instead of mkw-recomp's own assembly.
#include "sjlj.h"

#include "platform/plat_jmp.h"

typedef struct SjFrame {
    struct SjFrame *prev;
    PlatJmpBuf jb;
    uint64_t lo, hi, sp;
    Cpu *cpu;
    GuestFn body;
} SjFrame;

void rt_sj_owner(Cpu *c, GuestFn body, uint64_t lo, uint64_t hi) {
    SjFrame f = {(SjFrame *)c->sj, {0}, lo, hi, c->sp, c, body};
    volatile SjFrame *vf = &f;
    c->sj = &f;
    plat_setjmp(f.jb);   // 0 on entry; 1 when a guest longjmp lands in this function (cpu->pc says where)
    Cpu *cc = vf->cpu;
    cc->sj = (void *)vf;
    vf->body(cc);
    cc->sj = vf->prev;
}

void rt_sj_resume(Cpu *c) {
    for (SjFrame *f = c->sj; f; f = f->prev) {
        // the owner must still be live: its frame is at or above the restored guest stack pointer
        if (c->pc - f->lo < f->hi - f->lo && c->sp <= f->sp) {
            c->sj = f;
            plat_longjmp(f->jb);
        }
    }
}
