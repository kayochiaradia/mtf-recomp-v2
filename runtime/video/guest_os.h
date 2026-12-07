// The SDK's own nn::os functions the video overrides call on guest objects (lifted code, through rt_call): they bind a
// kernel event the host signals to the client's SystemEventType, destroy it, and make a MultiWait holder of it, so the
// game's waits stay the SDK's. doc: docs/dev/reference/movies.md#events
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "kernel/kernel.h"

enum { VOS_MANUAL_CLEAR = 0, VOS_AUTO_CLEAR = 1 };   // nn::os::EventClearMode

// The guest functions (resolved by name from the loaded modules on first use; the self-tests set their own).
typedef struct { uint64_t attach, destroy, holder; } VosFns;
void vos_set(const VosFns *f);

// Binds ev's readable side to the SystemEventType at ev_addr (a new handle the SystemEvent owns and closes when
// destroyed), as the SDK does with the decoder service's handle.
void vos_attach(Cpu *c, uint64_t ev_addr, KObject *ev, int clear_mode);
void vos_destroy(Cpu *c, uint64_t ev_addr);                  // nn::os::DestroySystemEvent
void vos_holder(Cpu *c, uint64_t holder, uint64_t ev_addr);  // nn::os::InitializeMultiWaitHolder(holder, SystemEvent)
