#ifndef HOST_AUDIO_H
#define HOST_AUDIO_H

/* Host-only extras for the headless audio backend: counters for tests and the
 * report printed at shutdown. Game code never includes this. */

#include "platform/audiocommon.h"

typedef struct {
    unsigned sounds_created, sounds_rejected;
    unsigned voices_started, voices_ended, voices_stolen, voices_dropped;
    unsigned stale_handle_calls;          /* control calls on a finished/stolen/garbage handle */
    unsigned stream_chunks, stream_underruns, stream_violations;
    unsigned peak_voices;
    int      active_voices;
    PlatSoundCheck last_reject;           /* why the most recent sound/stream was refused */
} HostAudioStats;

void host_audio_reset(void);              /* back to a fresh, empty state (tests call this) */
void host_audio_get_stats(HostAudioStats* out);
void host_audio_report(void);

#endif
