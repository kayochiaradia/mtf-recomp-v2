// The ADSP: the console's audio DSP, which runs the command lists the renderer's server makes and sends their
// DeviceSink output to the speakers. Here it is host code under the SDK's nn::audio::dsp functions (overridden by name)
// that runs each command with the SDK's own lifted command processor and sends the output to an AudioSink.
// doc: docs/dev/reference/audio.md#the-adsp
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "sink.h"

// Adds the nn::audio::dsp overrides to the registry and reads the audio options (before the boot).
void adsp_register(void);
void adsp_report(void);   // frames, underruns and timing, to the log

// For the self-tests: the command list walk and the DeviceSink output without the SDK's processor (dispatch = NULL
// runs only the DeviceSink commands); the frames go to sink.
typedef void (*AdspDispatch)(Cpu *c, uint64_t proc, uint64_t cmd);
uint64_t adsp_test_sink(AudioSink *sink, int layout);   // the frames Wait will leave queued on this sink
int adsp_test_process(Cpu *c, uint64_t list, uint64_t size, AdspDispatch dispatch);   // frames written
