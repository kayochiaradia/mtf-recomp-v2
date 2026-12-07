// The audio renderer's server: the console's own code for it, which the SDK carries (nn::audio::server), run on a
// thread of the system process as the audio system module runs it on the console. aud:u's interfaces (aud.c) forward
// each command here as a call of the server object's method; the ADSP under the server is audio/adsp.c.
// doc: docs/dev/reference/audio.md#the-server
#pragma once
#include <stdint.h>

#include "cpu.h"

// Runs fn on the server thread (c: that thread's registers) and returns when fn has returned. One call at a time.
typedef void (*AudsrvFn)(Cpu *c, void *ctx);
void audsrv_run(AudsrvFn fn, void *ctx);

// Inside fn: zeroed guest memory for the call's arguments (16-byte aligned), valid until fn returns.
uint64_t audsrv_scratch(uint64_t size);
// Inside fn: calls the method in vtable slot `slot` of the sf object at obj (the DFC ABI: x0 = obj, then the
// arguments; slot 0 AddReference, 1 Release, 4 + the command's index in the interface) and returns w0, the Result.
// s0: the float argument of a method that takes one (pass 0 otherwise).
uint32_t audsrv_method(Cpu *c, uint64_t obj, int slot, float s0, int n, const uint64_t *args);

// The server's IAudioRendererManager (the SDK's g_AudioRendererManager, through CreateAudioRendererManagerByDfc);
// 0 when the loaded SDK does not carry the server. Inside fn.
uint64_t audsrv_manager(Cpu *c);

// Inside fn, after OpenAudioRenderer made the renderer's sf object obj: what the audio module does with a new renderer
// and the SDK's copy of the server leaves out, which renders only when its client drives it (manual mode):
//  - its system event becomes an inter-process one (the SDK makes it in-process, sdk+0x20fc5c: no kernel handle for
//    QuerySystemEvent to give another process);
//  - it joins the render manager (AudioRenderSystemManager::Add: its thread renders every started renderer each
//    5 ms frame through nn::audio::dsp), marked where the server's close path looks (AudioRendererImpl + 0x49).
// doc: docs/dev/reference/audio.md#what-the-sdks-server-leaves-out
void audsrv_renderer_opened(Cpu *c, uint64_t obj);

// Registers the server thread's entry (a host function), before the boot.
void audsrv_register(void);
// For the self-tests (in their setup, before dispatch): the entry, and a thread without the SDK's nn::os object (the
// tests' server objects are host functions, which need none).
void audsrv_test_setup(void);
