/* Headless audio backend.
 *
 * Plays nothing, but behaves like the 3DS backend where it matters: the same voice
 * pool (24 voices, priority stealing, generation-checked handles), the same
 * validation of sound descriptions, and a simulated clock (one plat_audio_update()
 * call = 1/60 s) so voices finish and streams drain on the schedule real playback
 * would give. Problems the game causes show up in the report printed at shutdown
 * long before they reach hardware. */

#include "platform/audio.h"
#include "platform/audiocommon.h"
#include "platform/membudget.h"
#include "host_audio.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define HOST_MAX_VOICES      24
#define HOST_MAX_SOUNDS      256
#define HOST_CHUNK_BYTES     8192
#define HOST_STEP_SEC        (1.0 / 60.0)
#define HOST_STREAM_AHEAD    2            /* chunks of audio to keep buffered */
#define HOST_MAX_READS_PER_FILL 16

typedef struct { bool used; PlatSoundDesc desc; size_t bytes; } HostSound;

typedef struct {
    bool           stream, paused, booked;
    int            sound;                 /* index into sounds[] (non-stream) */
    PlatPlayParams params;
    double         pos;                   /* samples played so far (non-stream) */
    PlatSoundDesc  sdesc;                 /* stream format */
    PlatStreamRead read;
    void*          user;
    double         buffered;              /* stream: samples fetched but not yet played */
    bool           eof;
} HostVoice;

static struct {
    bool           inited;
    PlatVoicePool  pool;
    HostSound      sounds[HOST_MAX_SOUNDS];
    HostVoice      voices[HOST_MAX_VOICES];
    float          master;
    float          bus[PLAT_BUS_COUNT];
    HostAudioStats st;
} g;

static uint8_t g_scratch[HOST_CHUNK_BYTES];

void host_audio_reset(void)
{
    memset(&g, 0, sizeof g);
    plat_voicepool_init(&g.pool, HOST_MAX_VOICES);
    g.master = 1.0f;
    for (int i = 0; i < PLAT_BUS_COUNT; i++) g.bus[i] = 1.0f;
    g.inited = true;
}

static void ensure(void) { if (!g.inited) host_audio_reset(); }

void host_audio_get_stats(HostAudioStats* out)
{
    ensure();
    *out = g.st;
    out->active_voices = plat_voicepool_active_count(&g.pool);
}

void host_audio_report(void)
{
    ensure();
    printf("[host audio] sounds=%u voices started=%u ended=%u stolen=%u dropped=%u peak=%u, "
           "stream chunks=%u\n",
           g.st.sounds_created, g.st.voices_started, g.st.voices_ended, g.st.voices_stolen,
           g.st.voices_dropped, g.st.peak_voices, g.st.stream_chunks);
    if (g.st.sounds_rejected || g.st.stream_violations || g.st.stream_underruns || g.st.stale_handle_calls)
        printf("[host audio] issues: rejected sounds=%u (last: %s), stream violations=%u, "
               "stream underruns=%u, calls on stale handles=%u\n",
               g.st.sounds_rejected, plat_sound_check_name(g.st.last_reject),
               g.st.stream_violations, g.st.stream_underruns, g.st.stale_handle_calls);
}

/* ---------------------------------------------------------------- helpers */
static void sanitize(PlatPlayParams* p)
{
    if (!(p->volume >= 0.0f)) p->volume = 0.0f;                     /* also catches NaN */
    if (!(p->pan >= -1.0f)) p->pan = -1.0f;
    if (p->pan > 1.0f) p->pan = 1.0f;
    if (!(p->pitch >= 0.01f)) p->pitch = 0.01f;                     /* pitch must be > 0 */
    if ((unsigned)p->bus >= (unsigned)PLAT_BUS_COUNT) p->bus = PLAT_BUS_SFX;
    if (p->loop != PLAT_LOOP_OFF && p->loop != PLAT_LOOP_ON) p->loop = PLAT_LOOP_DEFAULT;
}

/* The buffers a stream voice would hold on the 3DS (3 chunks), booked so both backends show the same budget. */
#define HOST_STREAM_BOOK ((size_t)3 * 16384)
static void unbook_stream(HostVoice* v)
{
    if (v->booked) { plat_mem_release(PLAT_MEM_AUDIO, HOST_STREAM_BOOK); v->booked = false; }
}

static void finish(int slot)
{
    unbook_stream(&g.voices[slot]);
    plat_voicepool_release(&g.pool, slot);
    g.st.voices_ended++;
}

static int acquire_voice(const PlatPlayParams* params, PlatVoice* handle)
{
    uint32_t h;
    int stolen;
    int slot = plat_voicepool_acquire(&g.pool, params->priority, &h, &stolen);
    if (slot < 0) { g.st.voices_dropped++; return -1; }
    if (stolen) { g.st.voices_stolen++; g.st.voices_ended++; }
    unbook_stream(&g.voices[slot]);                     /* a stolen stream voice gives its buffers back */
    memset(&g.voices[slot], 0, sizeof g.voices[slot]);
    g.voices[slot].params = *params;
    g.st.voices_started++;
    int active = plat_voicepool_active_count(&g.pool);
    if ((unsigned)active > g.st.peak_voices) g.st.peak_voices = (unsigned)active;
    *handle = h;
    return slot;
}

static int live_slot(PlatVoice v, bool count_stale)
{
    ensure();
    int slot = plat_voicepool_lookup(&g.pool, v);
    if (slot < 0 && count_stale) g.st.stale_handle_calls++;
    return slot;
}

/* Top up a stream's buffer by asking the reader for chunks, checking each one. */
static void fill_stream(HostVoice* v)
{
    double target = HOST_STREAM_AHEAD * plat_audio_chunk_samples(v->sdesc.format, HOST_CHUNK_BYTES);
    for (int reads = 0; !v->eof && v->buffered < target && reads < HOST_MAX_READS_PER_FILL; reads++) {
        PlatStreamChunk ck;
        memset(&ck, 0, sizeof ck);
        v->read(v->user, g_scratch, HOST_CHUNK_BYTES, &ck);

        if (!plat_stream_chunk_valid(v->sdesc.format, &ck, HOST_CHUNK_BYTES)) {
            g.st.stream_violations++;
            v->eof = true;                                                /* a broken stream ends, never hangs */
            break;
        }
        if (ck.bytes == 0) { if (ck.end) v->eof = true; break; }          /* nothing ready (or done) */

        v->buffered += plat_audio_chunk_samples(v->sdesc.format, ck.bytes);
        g.st.stream_chunks++;
        if (ck.end) v->eof = true;
    }
}

/* ------------------------------------------------------------------- caps */
void plat_audio_get_caps(PlatAudioCaps* out)
{
    out->max_voices = HOST_MAX_VOICES;
    out->supports_adpcm = true;
    out->supports_stereo_pcm = true;
    out->stream_chunk_bytes = HOST_CHUNK_BYTES;
}

/* ----------------------------------------------------------------- sounds */
PlatSound plat_audio_sound_create(const void* data, size_t bytes, const PlatSoundDesc* desc)
{
    ensure();
    if (!data || !desc) { g.st.sounds_rejected++; g.st.last_reject = PLAT_SND_ERR_SIZE; return PLAT_SOUND_NONE; }
    PlatSoundCheck c = plat_sound_validate(desc, bytes);
    if (c != PLAT_SND_OK) { g.st.sounds_rejected++; g.st.last_reject = c; return PLAT_SOUND_NONE; }
    size_t need = plat_sound_bytes_needed(desc);
    if (!plat_mem_acquire(PLAT_MEM_AUDIO, need)) { g.st.sounds_rejected++; g.st.last_reject = PLAT_SND_ERR_SIZE; return PLAT_SOUND_NONE; }   /* over budget */
    for (int i = 0; i < HOST_MAX_SOUNDS; i++) {
        if (!g.sounds[i].used) {
            g.sounds[i].used = true;
            g.sounds[i].bytes = need;
            g.sounds[i].desc = *desc;
            g.st.sounds_created++;
            return (PlatSound)(i + 1);
        }
    }
    plat_mem_release(PLAT_MEM_AUDIO, need);
    g.st.sounds_rejected++;                                              /* sound table full */
    return PLAT_SOUND_NONE;
}

void plat_audio_sound_destroy(PlatSound s)
{
    ensure();
    if (s == PLAT_SOUND_NONE || s > HOST_MAX_SOUNDS || !g.sounds[s - 1].used) return;
    int idx = (int)s - 1;
    for (int slot = 0; slot < HOST_MAX_VOICES; slot++)
        if (g.pool.active[slot] && !g.voices[slot].stream && g.voices[slot].sound == idx) finish(slot);
    g.sounds[idx].used = false;
    plat_mem_release(PLAT_MEM_AUDIO, g.sounds[idx].bytes);
}

/* ----------------------------------------------------------------- voices */
void plat_audio_default_play_params(PlatPlayParams* out)
{
    out->volume = 1.0f;
    out->pan = 0.0f;
    out->pitch = 1.0f;
    out->bus = PLAT_BUS_SFX;
    out->priority = 0;
    out->loop = PLAT_LOOP_DEFAULT;
}

PlatVoice plat_audio_play(PlatSound s, const PlatPlayParams* params)
{
    ensure();
    if (s == PLAT_SOUND_NONE || s > HOST_MAX_SOUNDS || !g.sounds[s - 1].used) {
        g.st.stale_handle_calls++;
        return PLAT_VOICE_NONE;
    }
    PlatPlayParams p;
    if (params) p = *params; else plat_audio_default_play_params(&p);
    sanitize(&p);
    PlatVoice h;
    int slot = acquire_voice(&p, &h);
    if (slot < 0) return PLAT_VOICE_NONE;
    g.voices[slot].sound = (int)s - 1;
    return h;
}

PlatVoice plat_audio_stream_start(const PlatSoundDesc* desc, PlatStreamRead read, void* user,
                                  const PlatPlayParams* params)
{
    ensure();
    if (!desc || !read) { g.st.sounds_rejected++; g.st.last_reject = PLAT_SND_ERR_SIZE; return PLAT_VOICE_NONE; }

    PlatSoundDesc fmt = *desc;                       /* validate the format only: length and loops don't apply */
    fmt.num_samples = 1;
    fmt.loop = false;
    PlatSoundCheck c = plat_sound_validate(&fmt, plat_sound_bytes_needed(&fmt));
    if (c != PLAT_SND_OK) { g.st.sounds_rejected++; g.st.last_reject = c; return PLAT_VOICE_NONE; }

    PlatPlayParams p;
    if (params) p = *params; else plat_audio_default_play_params(&p);
    sanitize(&p);
    PlatVoice h;
    int slot = acquire_voice(&p, &h);
    if (slot < 0) return PLAT_VOICE_NONE;

    HostVoice* v = &g.voices[slot];
    if (!plat_mem_acquire(PLAT_MEM_AUDIO, HOST_STREAM_BOOK)) { finish(slot); g.st.voices_started--; return PLAT_VOICE_NONE; }   /* over budget */
    v->booked = true;
    v->stream = true;
    v->sdesc = fmt;
    v->read = read;
    v->user = user;
    fill_stream(v);
    return h;
}

void plat_audio_voice_stop(PlatVoice v)
{
    int slot = live_slot(v, true);
    if (slot >= 0) finish(slot);
}

void plat_audio_voice_pause(PlatVoice v, bool paused)
{
    int slot = live_slot(v, true);
    if (slot >= 0) g.voices[slot].paused = paused;
}

void plat_audio_voice_set_volume(PlatVoice v, float volume)
{
    int slot = live_slot(v, true);
    if (slot >= 0) { g.voices[slot].params.volume = volume; sanitize(&g.voices[slot].params); }
}

void plat_audio_voice_set_pan(PlatVoice v, float pan)
{
    int slot = live_slot(v, true);
    if (slot >= 0) { g.voices[slot].params.pan = pan; sanitize(&g.voices[slot].params); }
}

void plat_audio_voice_set_pitch(PlatVoice v, float pitch)
{
    int slot = live_slot(v, true);
    if (slot >= 0) { g.voices[slot].params.pitch = pitch; sanitize(&g.voices[slot].params); }
}

bool plat_audio_voice_is_playing(PlatVoice v)
{
    return live_slot(v, false) >= 0;
}

void plat_audio_set_master_volume(float volume)
{
    ensure();
    g.master = volume >= 0.0f ? (volume > 1.0f ? 1.0f : volume) : 0.0f;
}

void plat_audio_set_bus_volume(PlatAudioBus bus, float volume)
{
    ensure();
    if ((unsigned)bus >= (unsigned)PLAT_BUS_COUNT) return;
    g.bus[bus] = volume >= 0.0f ? (volume > 1.0f ? 1.0f : volume) : 0.0f;
}

/* ----------------------------------------------------------------- update */
void plat_audio_update(void)
{
    ensure();
    for (int slot = 0; slot < HOST_MAX_VOICES; slot++) {
        if (!g.pool.active[slot]) continue;
        HostVoice* v = &g.voices[slot];
        if (v->paused) continue;

        if (!v->stream) {
            const PlatSoundDesc* d = &g.sounds[v->sound].desc;
            int ls, le;
            v->pos += HOST_STEP_SEC * d->sample_rate * v->params.pitch;
            if (plat_sound_resolve_loop(d, v->params.loop, &ls, &le)) {
                double end = le + 1.0, len = end - ls;
                if (v->pos >= end) v->pos = ls + fmod(v->pos - end, len);
            } else if (v->pos >= d->num_samples) {
                finish(slot);
            }
        } else {
            v->buffered -= HOST_STEP_SEC * v->sdesc.sample_rate * v->params.pitch;
            if (v->buffered <= 0.0) {
                if (v->eof) { finish(slot); continue; }
                v->buffered = 0.0;
                g.st.stream_underruns++;
            }
            fill_stream(v);
        }
    }
}
