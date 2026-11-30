#ifndef PLATFORM_AUDIOCOMMON_H
#define PLATFORM_AUDIOCOMMON_H

/* Backend-independent audio logic (src/platform/common/audiocommon.c):
 * size/validation rules for sound descriptions, loop resolution, pan and
 * volume math, and the voice pool that hands out generation-checked handles
 * and decides who gets stolen when every voice is busy. Both backends use it,
 * so the host build exercises exactly the logic that runs on the 3DS. */

#include "platform/audio.h"

#define PLAT_ADPCM_FRAME_SAMPLES 14
#define PLAT_ADPCM_FRAME_BYTES   8

/* Bytes of DSP-ADPCM holding num_samples (a short final frame is stored without
 * padding: 1 header byte plus ceil(remainder / 2)). 0 for num_samples <= 0. */
size_t plat_adpcm_bytes_for_samples(int num_samples);

/* Bytes of sample data a description needs; 0 if the format is invalid. */
size_t plat_sound_bytes_needed(const PlatSoundDesc* d);

typedef enum {
    PLAT_SND_OK = 0,
    PLAT_SND_ERR_FORMAT,        /* unknown format value */
    PLAT_SND_ERR_RATE,          /* sample rate <= 0 */
    PLAT_SND_ERR_SAMPLES,       /* num_samples <= 0 */
    PLAT_SND_ERR_SIZE,          /* fewer data bytes than the description needs */
    PLAT_SND_ERR_LOOP,          /* loop points out of range or start >= end */
    PLAT_SND_ERR_LOOP_ALIGN,    /* ADPCM loop start not on a 14-sample frame boundary */
    PLAT_SND_ERR_ADPCM_STATE    /* ADPCM state names a predictor index above 7 */
} PlatSoundCheck;

PlatSoundCheck plat_sound_validate(const PlatSoundDesc* d, size_t data_bytes);
const char*    plat_sound_check_name(PlatSoundCheck c);

/* Samples held by `bytes` of encoded data in format f (PCM: whole sample frames;
 * ADPCM: 14 per whole frame plus 2 per data byte of a short final frame). A short
 * ADPCM final frame holding an odd number of samples is counted one sample high,
 * because its last byte is only half used and the byte count cannot show that. */
int  plat_audio_chunk_samples(PlatSoundFormat f, int bytes);

/* Is this chunk from a stream reader acceptable? Zero-byte chunks are fine (the
 * caller decides what they mean). Otherwise bytes must fit in `capacity` and be
 * whole sample frames (PCM) or whole 8-byte frames (ADPCM) unless it is the final
 * chunk, and an ADPCM reset state must name a predictor index of 7 or less. */
bool plat_stream_chunk_valid(PlatSoundFormat f, const PlatStreamChunk* ck, int capacity);

/* Decide whether a play call loops, and over which samples. Returns true when
 * looping. With no usable loop points, PLAT_LOOP_ON loops the whole sound. */
bool plat_sound_resolve_loop(const PlatSoundDesc* d, PlatLoopMode mode, int* start, int* end);

/* Equal-power pan law. pan is clamped to -1..1, volume to >= 0. At center each
 * side gets volume * 0.7071. */
void  plat_audio_pan_gains(float volume, float pan, float* left, float* right);
/* master * bus * voice, each clamped to >= 0. */
float plat_audio_effective_volume(float master, float bus, float voice);

/* ---- voice pool ---- */
#define PLAT_VOICEPOOL_MAX 32

typedef struct {
    int      count;
    uint32_t generation[PLAT_VOICEPOOL_MAX];   /* never 0 */
    bool     active[PLAT_VOICEPOOL_MAX];
    int      priority[PLAT_VOICEPOOL_MAX];
    uint32_t seq[PLAT_VOICEPOOL_MAX];          /* start order, to find the oldest */
    uint32_t next_seq;
} PlatVoicePool;

/* count must be 1..PLAT_VOICEPOOL_MAX. */
bool plat_voicepool_init(PlatVoicePool* p, int count);

/* Take a slot for a new voice. Returns the slot and its handle, or -1 if every
 * slot is busy with a higher priority. *stolen is set to 1 when an active voice
 * was taken over (the caller must silence that slot's hardware voice), else 0.
 * Free slots are preferred; otherwise the lowest-priority voice (oldest on ties)
 * is stolen if its priority <= `priority`. */
int  plat_voicepool_acquire(PlatVoicePool* p, int priority, uint32_t* handle, int* stolen);

/* Free a slot. Every handle issued for it becomes stale. */
void plat_voicepool_release(PlatVoicePool* p, int slot);

/* Slot for a live handle, or -1 for stale, freed or garbage handles (including 0). */
int  plat_voicepool_lookup(const PlatVoicePool* p, uint32_t handle);

int  plat_voicepool_active_count(const PlatVoicePool* p);

#endif /* PLATFORM_AUDIOCOMMON_H */
