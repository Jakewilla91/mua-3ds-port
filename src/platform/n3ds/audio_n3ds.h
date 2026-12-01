#ifndef AUDIO_N3DS_H
#define AUDIO_N3DS_H
#include <stdbool.h>

/* Tell the audio backend whether ndspInit() succeeded. While false, play and stream
 * calls return PLAT_VOICE_NONE (logged once) instead of touching NDSP. */
void n3ds_audio_set_available(bool available);

#endif
