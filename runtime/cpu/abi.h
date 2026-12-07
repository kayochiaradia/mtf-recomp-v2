// AAPCS64 argument and result access for host functions: what a guest caller put in x0-x7 / v0-v7 and on its stack,
// and where the guest expects the result. doc: docs/dev/reference/loader.md#host-functions
//
// Ported from mkw-recomp runtime/core/base/host.h @ 6de36c19aea8e8818a0b20ae403e7e72a40a162a (MIT, Copyright (c)
// 2026 Adrià): the seven helpers, unchanged.
#pragma once
#include <stdint.h>
#include <string.h>

#include "cpu.h"

// Integer or pointer argument i: x0-x7, then the caller's stack, 8 bytes a slot.
static inline uint64_t arg_x(const Cpu *c, int i) { return i < 8 ? c->x[i] : LD64(c->sp + 8 * (uint64_t)(i - 8)); }
static inline void *arg_p(const Cpu *c, int i) { return (void *)(uintptr_t)arg_x(c, i); }
// Floating-point argument i (its own count: v0-v7).
static inline float arg_s(const Cpu *c, int i) { uint32_t b = (uint32_t)c->v[i]; float f; memcpy(&f, &b, 4); return f; }
static inline double arg_d(const Cpu *c, int i) { uint64_t b = (uint64_t)c->v[i]; double d; memcpy(&d, &b, 8); return d; }
static inline void ret_x(Cpu *c, uint64_t v) { c->x[0] = v; }
static inline void ret_s(Cpu *c, float f) { uint32_t b; memcpy(&b, &f, 4); c->v[0] = b; }
static inline void ret_d(Cpu *c, double d) { uint64_t b; memcpy(&b, &d, 8); c->v[0] = b; }
