#ifndef PLATFORM_AUDIO_H
#define PLATFORM_AUDIO_H

/* Audio interface.
 *
 * Shaped after what a Wii game asks of its sound engine (DSP-ADPCM sounds with
 * loop points, per-voice volume/pan/pitch, music/sfx/voice volume sliders,
 * streamed music) and what the 3DS audio DSP (NDSP) can do. Game code only
 * sees this file; backends translate:
 *   - host: validates and simulates playback timing, plays nothing
 *   - n3ds: NDSP channels (see docs/AUDIO_MAPPING.md for gaps and unverified bits)
 *
 * Sounds are immutable data you create once and play many times; a voice is one
 * playing instance. Voice handles carry a generation counter, so a handle that
 * outlived its voice (finished, stopped, or stolen for a higher-priority sound)
 * is safely rejected instead of controlling whatever reused the slot.
 *
 * Call plat_audio_update() once per frame (main.c does).
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ------------------------------------------------------------------ */
/* Capabilities                                                        */
/* ------------------------------------------------------------------ */
typedef struct {
    int  max_voices;            /* simultaneous voices (3DS NDSP: 24 channels) */
    bool supports_adpcm;        /* DSP-ADPCM played natively */
    bool supports_stereo_pcm;
    int  stream_chunk_bytes;    /* suggested chunk size for streams (multiple of 8) */
} PlatAudioCaps;

void plat_audio_get_caps(PlatAudioCaps* out);

/* ------------------------------------------------------------------ */
/* Sounds                                                              */
/* ------------------------------------------------------------------ */
typedef uint32_t PlatSound;
#define PLAT_SOUND_NONE 0u

typedef enum {
    PLAT_SND_PCM16_MONO,
    PLAT_SND_PCM16_STEREO,     /* interleaved L,R */
    PLAT_SND_ADPCM_MONO        /* Nintendo DSP-ADPCM, 14 samples per 8-byte frame.
                                * Stereo ADPCM is two mono sounds played together. */
} PlatSoundFormat;

/* DSP-ADPCM decoder state at some sample position. The fields mirror the
 * .dsp file header (tools/assetconv/dspadpcm.py): ps = the frame's header byte
 * (predictor index in the high nibble, scale exponent in the low), then the
 * previous two output samples. */
typedef struct {
    uint8_t predictor_scale;
    int16_t hist1, hist2;
} PlatAdpcmState;

typedef struct {
    PlatSoundFormat format;
    int      sample_rate;         /* Hz of the stored data */
    int      num_samples;         /* per channel */

    /* ADPCM only */
    int16_t        adpcm_coefs[16];   /* 8 predictor pairs, as in the .dsp header */
    PlatAdpcmState adpcm_start;       /* state at sample 0 (header byte of frame 0, zero history) */

    /* Looping. The loop covers [loop_start, loop_end] inclusive; audio before
     * loop_start plays once as an intro. */
    bool     loop;                /* loop by default (see PlatPlayParams.loop) */
    int      loop_start;          /* ADPCM: must be a multiple of 14 */
    int      loop_end;            /* usually num_samples - 1 */
    PlatAdpcmState adpcm_loop;        /* ADPCM: state at loop_start */
} PlatSoundDesc;

/* The backend copies `data`; the caller may free it afterwards. Returns
 * PLAT_SOUND_NONE if the description does not match the data (see
 * plat_sound_validate() in platform/audiocommon.h for the exact rules). */
PlatSound plat_audio_sound_create(const void* data, size_t bytes, const PlatSoundDesc* desc);
/* Stops every voice still playing this sound. */
void      plat_audio_sound_destroy(PlatSound s);

/* ------------------------------------------------------------------ */
/* Voices                                                              */
/* ------------------------------------------------------------------ */
typedef uint32_t PlatVoice;
#define PLAT_VOICE_NONE 0u

typedef enum { PLAT_BUS_SFX, PLAT_BUS_MUSIC, PLAT_BUS_VOICE, PLAT_BUS_COUNT } PlatAudioBus;
typedef enum { PLAT_LOOP_DEFAULT, PLAT_LOOP_OFF, PLAT_LOOP_ON } PlatLoopMode;

typedef struct {
    float        volume;     /* 0..1 (values above 1 amplify; may clip) */
    float        pan;        /* -1 left .. 0 center .. +1 right */
    float        pitch;      /* playback speed multiplier, 1.0 = normal; must be > 0 */
    PlatAudioBus bus;
    int          priority;   /* when every voice is busy, a new sound steals the lowest-
                              * priority voice (oldest on ties) if that voice's priority
                              * is <= the new one's; otherwise the new sound is dropped */
    PlatLoopMode loop;       /* ON with no loop points loops the whole sound */
} PlatPlayParams;

void plat_audio_default_play_params(PlatPlayParams* out);   /* 1, 0, 1, SFX, 0, DEFAULT */

/* params may be NULL for defaults. Returns PLAT_VOICE_NONE if the sound is
 * invalid or the voice was dropped for priority. */
PlatVoice plat_audio_play(PlatSound s, const PlatPlayParams* params);

/* All of these ignore a stale or unknown handle (voice already finished,
 * stopped or stolen). is_playing returns false for such handles. */
void plat_audio_voice_stop(PlatVoice v);
void plat_audio_voice_pause(PlatVoice v, bool paused);
void plat_audio_voice_set_volume(PlatVoice v, float volume);
void plat_audio_voice_set_pan(PlatVoice v, float pan);
void plat_audio_voice_set_pitch(PlatVoice v, float pitch);
bool plat_audio_voice_is_playing(PlatVoice v);

/* Volume sliders. Final gain = master * bus * voice volume. All 0..1. */
void plat_audio_set_master_volume(float volume);
void plat_audio_set_bus_volume(PlatAudioBus bus, float volume);

/* ------------------------------------------------------------------ */
/* Streaming (music too large to hold in memory)                       */
/* ------------------------------------------------------------------ */
/* What a stream reader hands back for each chunk. */
typedef struct {
    int            bytes;        /* bytes written to dst; 0 = nothing ready yet (an underrun if
                                  * playback catches up) */
    bool           end;          /* this is the last chunk: stop after it plays */
    bool           reset_state;  /* ADPCM: the decoder state at the START of this chunk is
                                  * `state`. Set it whenever the stream jumps, e.g. back to
                                  * the loop start. Otherwise decoding continues seamlessly. */
    PlatAdpcmState state;
} PlatStreamChunk;

/* Fill dst with up to `capacity` bytes of the next encoded audio. For ADPCM,
 * `bytes` must be a multiple of 8 (whole frames) except in the final chunk; for
 * PCM, whole sample frames. To loop a stream, keep returning data from the loop
 * start with reset_state set on the first chunk after the jump. */
typedef void (*PlatStreamRead)(void* user, uint8_t* dst, int capacity, PlatStreamChunk* out);

/* desc supplies format, sample_rate and (for ADPCM) coefficients and the
 * starting state; num_samples and the loop fields are ignored. The returned
 * voice is controlled like any other. Returns PLAT_VOICE_NONE on invalid desc
 * or when dropped for priority. */
PlatVoice plat_audio_stream_start(const PlatSoundDesc* desc, PlatStreamRead read, void* user,
                                  const PlatPlayParams* params);

/* Once per frame: retires finished voices and refills streams. */
void plat_audio_update(void);

#endif /* PLATFORM_AUDIO_H */
