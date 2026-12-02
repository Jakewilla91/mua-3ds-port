/* Runs the game's audio smoke test against the host audio backend for a few cycles: every sound must
 * create, the stream reader must obey the stream rules (no violations, no underruns), and every
 * voice must end. */
#include "audio_smoke.h"
#include "platform/audio.h"
#include "host_audio.h"
#include <stdarg.h>
#include <stdio.h>

void plat_log(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    host_audio_reset();
    CHECK(audio_smoke_init());
    HostAudioStats s;
    host_audio_get_stats(&s);
    CHECK(s.sounds_created == 2 && s.sounds_rejected == 0);

    for (int i = 0; i < 60 * 16 * 3; i++) {          /* three 16 s cycles at 60 fps */
        audio_smoke_update(1.0f / 60.0f);
        plat_audio_update();
    }
    host_audio_get_stats(&s);
    /* per cycle: beep, loop, stream L, stream R, loop at pitch 2, loop on music bus = 6 voices */
    CHECK(s.voices_started == 18);
    CHECK(s.voices_dropped == 0 && s.voices_stolen == 0);
    CHECK(s.stream_violations == 0);
    CHECK(s.stream_underruns == 0);
    CHECK(s.stream_chunks > 0);
    CHECK(s.peak_voices <= 2);                        /* nothing piles up */
    audio_smoke_shutdown();
    host_audio_get_stats(&s);
    CHECK(s.active_voices == 0);
    printf(failures ? "audio_smoke: %d FAILED\n" : "audio_smoke: all passed\n", failures);
    return failures != 0;
}
