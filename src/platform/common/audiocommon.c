#include "platform/audiocommon.h"
#include <math.h>
#include <string.h>

/* ---------------------------------------------------------------- sizes */
size_t plat_adpcm_bytes_for_samples(int n)
{
    if (n <= 0) return 0;
    size_t full = (size_t)(n / PLAT_ADPCM_FRAME_SAMPLES);
    size_t rem  = (size_t)(n % PLAT_ADPCM_FRAME_SAMPLES);
    return full * PLAT_ADPCM_FRAME_BYTES + (rem ? 1 + (rem + 1) / 2 : 0);
}

size_t plat_sound_bytes_needed(const PlatSoundDesc* d)
{
    if (d->num_samples <= 0) return 0;
    switch (d->format) {
        case PLAT_SND_PCM16_MONO:   return (size_t)d->num_samples * 2;
        case PLAT_SND_PCM16_STEREO: return (size_t)d->num_samples * 4;
        case PLAT_SND_ADPCM_MONO:   return plat_adpcm_bytes_for_samples(d->num_samples);
        default:                    return 0;
    }
}

/* ----------------------------------------------------------- validation */
PlatSoundCheck plat_sound_validate(const PlatSoundDesc* d, size_t data_bytes)
{
    if (d->format != PLAT_SND_PCM16_MONO && d->format != PLAT_SND_PCM16_STEREO &&
        d->format != PLAT_SND_ADPCM_MONO)
        return PLAT_SND_ERR_FORMAT;
    if (d->sample_rate <= 0) return PLAT_SND_ERR_RATE;
    if (d->num_samples <= 0) return PLAT_SND_ERR_SAMPLES;
    if (data_bytes < plat_sound_bytes_needed(d)) return PLAT_SND_ERR_SIZE;

    int adpcm = d->format == PLAT_SND_ADPCM_MONO;
    if (adpcm && (d->adpcm_start.predictor_scale >> 4) > 7) return PLAT_SND_ERR_ADPCM_STATE;

    if (d->loop) {
        if (d->loop_start < 0 || d->loop_end >= d->num_samples || d->loop_start >= d->loop_end)
            return PLAT_SND_ERR_LOOP;
        if (adpcm) {
            if (d->loop_start % PLAT_ADPCM_FRAME_SAMPLES) return PLAT_SND_ERR_LOOP_ALIGN;
            if ((d->adpcm_loop.predictor_scale >> 4) > 7) return PLAT_SND_ERR_ADPCM_STATE;
        }
    }
    return PLAT_SND_OK;
}

const char* plat_sound_check_name(PlatSoundCheck c)
{
    switch (c) {
        case PLAT_SND_OK:               return "ok";
        case PLAT_SND_ERR_FORMAT:       return "unknown format";
        case PLAT_SND_ERR_RATE:         return "bad sample rate";
        case PLAT_SND_ERR_SAMPLES:      return "no samples";
        case PLAT_SND_ERR_SIZE:         return "data shorter than description";
        case PLAT_SND_ERR_LOOP:         return "bad loop points";
        case PLAT_SND_ERR_LOOP_ALIGN:   return "ADPCM loop start not frame aligned";
        case PLAT_SND_ERR_ADPCM_STATE:  return "ADPCM predictor index above 7";
        default:                        return "?";
    }
}

bool plat_sound_resolve_loop(const PlatSoundDesc* d, PlatLoopMode mode, int* start, int* end)
{
    bool looping = (mode == PLAT_LOOP_ON) || (mode == PLAT_LOOP_DEFAULT && d->loop);
    if (!looping) return false;
    int s = d->loop_start, e = d->loop_end;
    if (!d->loop || s < 0 || e >= d->num_samples || s >= e) { s = 0; e = d->num_samples - 1; }
    *start = s;
    *end = e;
    return true;
}

/* --------------------------------------------------------------- streams */
int plat_audio_chunk_samples(PlatSoundFormat f, int bytes)
{
    if (bytes <= 0) return 0;
    switch (f) {
        case PLAT_SND_PCM16_MONO:   return bytes / 2;
        case PLAT_SND_PCM16_STEREO: return bytes / 4;
        case PLAT_SND_ADPCM_MONO: {
            int rem = bytes % PLAT_ADPCM_FRAME_BYTES;
            return (bytes / PLAT_ADPCM_FRAME_BYTES) * PLAT_ADPCM_FRAME_SAMPLES + (rem > 1 ? (rem - 1) * 2 : 0);
        }
        default: return 0;
    }
}

bool plat_stream_chunk_valid(PlatSoundFormat f, const PlatStreamChunk* ck, int capacity)
{
    if (ck->bytes < 0 || ck->bytes > capacity) return false;
    if (ck->bytes == 0) return true;
    int unit;
    switch (f) {
        case PLAT_SND_PCM16_MONO:   unit = 2; break;
        case PLAT_SND_PCM16_STEREO: unit = 4; break;
        case PLAT_SND_ADPCM_MONO:   unit = PLAT_ADPCM_FRAME_BYTES; break;
        default: return false;
    }
    if (ck->bytes % unit && !ck->end) return false;
    if (f == PLAT_SND_ADPCM_MONO && ck->reset_state && (ck->state.predictor_scale >> 4) > 7) return false;
    return true;
}

/* ------------------------------------------------------------- gain math */
void plat_audio_pan_gains(float volume, float pan, float* left, float* right)
{
    if (volume < 0.0f) volume = 0.0f;
    if (pan < -1.0f) pan = -1.0f;
    if (pan >  1.0f) pan =  1.0f;
    float angle = (pan + 1.0f) * 0.78539816339f;          /* 0 .. pi/2 */
    *left  = volume * cosf(angle);
    *right = volume * sinf(angle);
}

float plat_audio_effective_volume(float master, float bus, float voice)
{
    if (master < 0.0f) master = 0.0f;
    if (bus < 0.0f) bus = 0.0f;
    if (voice < 0.0f) voice = 0.0f;
    return master * bus * voice;
}

/* ------------------------------------------------------------ voice pool */
static uint32_t next_gen(uint32_t g)
{
    g = (g + 1u) & 0xFFFFFFu;
    return g ? g : 1u;                                     /* 0 is reserved so a handle is never 0 */
}

static uint32_t make_handle(uint32_t gen, int slot) { return (gen << 8) | (uint32_t)slot; }

bool plat_voicepool_init(PlatVoicePool* p, int count)
{
    if (count < 1 || count > PLAT_VOICEPOOL_MAX) return false;
    memset(p, 0, sizeof *p);
    p->count = count;
    for (int i = 0; i < count; i++) p->generation[i] = 1u;
    return true;
}

int plat_voicepool_acquire(PlatVoicePool* p, int priority, uint32_t* handle, int* stolen)
{
    int slot = -1;
    *stolen = 0;
    for (int i = 0; i < p->count; i++)
        if (!p->active[i]) { slot = i; break; }

    if (slot < 0) {
        int victim = 0;
        for (int i = 1; i < p->count; i++) {
            if (p->priority[i] < p->priority[victim] ||
                (p->priority[i] == p->priority[victim] && p->seq[i] < p->seq[victim]))
                victim = i;
        }
        if (p->priority[victim] > priority) return -1;     /* everyone outranks the newcomer */
        slot = victim;
        p->generation[slot] = next_gen(p->generation[slot]);   /* old handle goes stale */
        *stolen = 1;
    }

    p->active[slot] = true;
    p->priority[slot] = priority;
    p->seq[slot] = p->next_seq++;
    *handle = make_handle(p->generation[slot], slot);
    return slot;
}

void plat_voicepool_release(PlatVoicePool* p, int slot)
{
    if (slot < 0 || slot >= p->count || !p->active[slot]) return;
    p->active[slot] = false;
    p->generation[slot] = next_gen(p->generation[slot]);
}

int plat_voicepool_lookup(const PlatVoicePool* p, uint32_t handle)
{
    int slot = (int)(handle & 0xFFu);
    if (slot >= p->count || !p->active[slot]) return -1;
    return (handle >> 8) == p->generation[slot] ? slot : -1;
}

int plat_voicepool_active_count(const PlatVoicePool* p)
{
    int n = 0;
    for (int i = 0; i < p->count; i++) n += p->active[i] ? 1 : 0;
    return n;
}
