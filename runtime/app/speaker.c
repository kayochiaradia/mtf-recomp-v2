// See speaker.h. doc: docs/dev/reference/input.md#hits-on-the-controllers-speaker
#include "speaker.h"

#include "audio/pad_sounds.h"
#include "audio/sound_start.h"
#include "fs/archive_file.h"
#include "input/pad_speaker.h"

static int g_wanted, g_loading;   // the gamepads thread's

static void want(int on) {
    g_wanted = on;
    sound_start_want(on);
}
static int next(uint32_t *number, uint64_t *ns) {
    if (g_wanted && !g_loading && archive_file_state() > 0) {   // once a run, and only for a player who asked
        g_loading = 1;
        pad_sounds_load(&(PadSoundFile){archive_file_size(), archive_file_read});
    }
    SoundStart s;
    if (!sound_start_next(&s)) return 0;
    *number = s.number, *ns = s.ns;
    return 1;
}
static int find(uint32_t number, SpeakerSound *out) {
    const PadSound *s = pad_sounds_find(number);
    if (!s) return 0;
    *out = (SpeakerSound){.pcm = s->pcm, .frames = s->frames, .rate = s->rate, .fever = s->fever};
    return 1;
}

void speaker_wire(void) { pad_speaker_source(&(SpeakerSource){.want = want, .next = next, .find = find}); }
