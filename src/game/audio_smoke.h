#ifndef AUDIO_SMOKE_H
#define AUDIO_SMOKE_H

#include <stdbool.h>

/* Audio smoke test. A 16-second loop of sounds that exercises every playback path of the audio
 * interface; each event is also written to the log. Expected, by time within each cycle:
 *
 *    0.0  PCM beep, 440 Hz, 0.25 s                       (control: PCM16 mono)
 *    2.0  ADPCM sound, loop ON: short low blip (320 Hz) then a steady 640 Hz tone, no clicks
 *    4.0  that voice is stopped; the tone ends
 *    5.0  ADPCM stream, 400 Hz, panned fully LEFT, ends by itself after 1.5 s
 *    7.0  the same stream, panned fully RIGHT
 *    9.0  the looping ADPCM sound at pitch 2.0: one octave up (1280 Hz), until 10.5
 *   12.0  the looping ADPCM sound on the MUSIC bus with the bus at 0.2: same tone, much quieter, until 13.0
 *
 * Log lines "audio_smoke: ..." give the voice handles and is_playing checks; those that expect a value say
 * "expect 0/1". Clicks at the stream wrap (about 57 per second) would mean the ADPCM reset state is wrong. */
bool audio_smoke_init(void);
void audio_smoke_update(float dt);
void audio_smoke_shutdown(void);

#endif
