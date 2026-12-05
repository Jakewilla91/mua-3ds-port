/* 3DS audio backend (NDSP, libctru).
 *
 * STATUS: UNTESTED. Written without a devkitPro toolchain, a 3DS or an emulator.
 * Everything that does NOT depend on NDSP (voice allocation and stealing, handle
 * checking, loop resolution, pan/volume math, sound validation, stream chunk
 * checks) lives in src/platform/common/audiocommon.c and is covered by the host
 * tests. What is written from memory of the libctru API, and must be checked
 * against the headers you have installed:
 *   [A] struct and enum names: ndspWaveBuf, ndspAdpcmData{index,history0,history1},
 *       NDSP_WBUF_DONE, NDSP_FORMAT_*, NDSP_INTERP_LINEAR
 *   [B] ndspChnSetMix(): that mix[0] / mix[1] are the main left / right gains
 *   [C] ndspAdpcmData.index taking the whole DSP-ADPCM header byte (predictor<<4 | scale)
 *   [D] streams: that NDSP carries the ADPCM decoder state from one queued buffer into
 *       the next when adpcm_data is NULL. If it does not, every chunk needs its state
 *       supplied: have the converter emit a per-chunk state table and set
 *       reset_state on every chunk from the reader.
 *   [E] sound data and stream chunks must live in linear memory and be cache-flushed
 *   [F] NDSP needs the console's DSP firmware (dspfirm.cdc) dumped to the SD card for
 *       homebrew; ndspInit() fails without it
 */

#include "platform/audio.h"
#include "platform/audiocommon.h"
#include "platform/platform.h"     /* plat_log */
#include "audio_n3ds.h"
#include "platform/membudget.h"
#include <3ds.h>
#include <string.h>

#define N3DS_VOICES      24            /* NDSP has 24 channels */
#define N3DS_MAX_SOUNDS  128
#define STREAM_BUFS      3
#define STREAM_CHUNK     16384         /* multiple of 8 and 4 */

typedef struct { bool used; PlatSoundDesc desc; void* data; size_t bytes; } Snd;

typedef struct {
    bool           stream, paused, fresh, eof, got_first;
    int            sound;
    PlatPlayParams params;
    PlatSoundDesc  sdesc;                      /* stream format */
    ndspWaveBuf    wb[STREAM_BUFS];            /* sounds use wb[0] (and wb[1] for an intro + loop) */
    ndspAdpcmData  adpcm[STREAM_BUFS];
    bool           queued[STREAM_BUFS];
    uint8_t*       chunks;                     /* STREAM_BUFS * STREAM_CHUNK bytes, linear memory */
    PlatStreamRead read;
    void*          user;
} Voice;

static struct {
    bool          inited;
    PlatVoicePool pool;
    Snd           sounds[N3DS_MAX_SOUNDS];
    Voice         voices[N3DS_VOICES];
    float         master;
    float         bus[PLAT_BUS_COUNT];
} g;

static bool g_available;        /* ndspInit succeeded */
static bool g_warned_unavailable;
static int  g_play_logs;        /* log the first few play results */

void n3ds_audio_set_available(bool available) { g_available = available; }

static bool audio_usable(const char* what)
{
    if (g_available) return true;
    if (!g_warned_unavailable) {
        g_warned_unavailable = true;
        plat_log("audio: %s ignored, NDSP was not initialised (is dspfirm.cdc present?)", what);
    }
    return false;
}

static void ensure(void)
{
    if (g.inited) return;
    memset(&g, 0, sizeof g);
    plat_voicepool_init(&g.pool, N3DS_VOICES);
    g.master = 1.0f;
    for (int i = 0; i < PLAT_BUS_COUNT; i++) g.bus[i] = 1.0f;
    g.inited = true;
}

/* ---------------------------------------------------------------- helpers */
static u16 ndsp_format(PlatSoundFormat f)
{
    switch (f) {
        case PLAT_SND_PCM16_STEREO: return NDSP_FORMAT_STEREO_PCM16;
        case PLAT_SND_ADPCM_MONO:   return NDSP_FORMAT_MONO_ADPCM;
        default:                    return NDSP_FORMAT_MONO_PCM16;
    }
}

static void adpcm_from(ndspAdpcmData* out, const PlatAdpcmState* s)
{
    out->index = s->predictor_scale;                                  /* [C] */
    out->history0 = s->hist1;
    out->history1 = s->hist2;
}

static void sanitize(PlatPlayParams* p)
{
    if (!(p->volume >= 0.0f)) p->volume = 0.0f;
    if (!(p->pan >= -1.0f)) p->pan = -1.0f;
    if (p->pan > 1.0f) p->pan = 1.0f;
    if (!(p->pitch >= 0.01f)) p->pitch = 0.01f;
    if ((unsigned)p->bus >= (unsigned)PLAT_BUS_COUNT) p->bus = PLAT_BUS_SFX;
    if (p->loop != PLAT_LOOP_OFF && p->loop != PLAT_LOOP_ON) p->loop = PLAT_LOOP_DEFAULT;
}

static int voice_rate_source(const Voice* v, const PlatSoundDesc** out_desc, const Snd* snds)
{
    *out_desc = v->stream ? &v->sdesc : &snds[v->sound].desc;
    return (*out_desc)->sample_rate;
}

static void apply_mix(int slot)
{
    const Voice* v = &g.voices[slot];
    float gain = plat_audio_effective_volume(g.master, g.bus[v->params.bus], v->params.volume);
    float l, r;
    float mix[12];
    plat_audio_pan_gains(gain, v->params.pan, &l, &r);
    memset(mix, 0, sizeof mix);
    mix[0] = l;                                                       /* [B] */
    mix[1] = r;
    ndspChnSetMix(slot, mix);
}

static void apply_rate(int slot)
{
    const PlatSoundDesc* d;
    int rate = voice_rate_source(&g.voices[slot], &d, g.sounds);
    ndspChnSetRate(slot, (float)rate * g.voices[slot].params.pitch);
}

static void configure_channel(int slot, const PlatSoundDesc* d)
{
    ndspChnReset(slot);
    ndspChnSetInterp(slot, NDSP_INTERP_LINEAR);
    ndspChnSetFormat(slot, ndsp_format(d->format));
    if (d->format == PLAT_SND_ADPCM_MONO) ndspChnSetAdpcmCoefs(slot, (u16*)d->adpcm_coefs);
    apply_rate(slot);
    apply_mix(slot);
}

/* Silence a channel and free anything the voice owned. Does not touch the pool. */
static void hw_stop(int slot)
{
    Voice* v = &g.voices[slot];
    ndspChnWaveBufClear(slot);
    ndspChnReset(slot);
    if (v->chunks) { linearFree(v->chunks); v->chunks = NULL; plat_mem_release(PLAT_MEM_AUDIO, (size_t)STREAM_BUFS * STREAM_CHUNK); }
}

static void finish(int slot)
{
    hw_stop(slot);
    plat_voicepool_release(&g.pool, slot);
}

static int acquire_voice(const PlatPlayParams* params, PlatVoice* handle)
{
    uint32_t h;
    int stolen;
    int slot = plat_voicepool_acquire(&g.pool, params->priority, &h, &stolen);
    if (slot < 0) return -1;
    if (stolen) hw_stop(slot);                       /* the old voice is still sounding: cut it */
    memset(&g.voices[slot], 0, sizeof g.voices[slot]);
    g.voices[slot].params = *params;
    g.voices[slot].fresh = true;
    *handle = h;
    return slot;
}

static int live_slot(PlatVoice v)
{
    ensure();
    return plat_voicepool_lookup(&g.pool, v);
}

/* ------------------------------------------------------------------- caps */
void plat_audio_get_caps(PlatAudioCaps* out)
{
    out->max_voices = N3DS_VOICES;
    out->supports_adpcm = true;
    out->supports_stereo_pcm = true;
    out->stream_chunk_bytes = STREAM_CHUNK;
}

/* ----------------------------------------------------------------- sounds */
PlatSound plat_audio_sound_create(const void* data, size_t bytes, const PlatSoundDesc* desc)
{
    ensure();
    if (!data || !desc || plat_sound_validate(desc, bytes) != PLAT_SND_OK) return PLAT_SOUND_NONE;
    size_t need = plat_sound_bytes_needed(desc);
    for (int i = 0; i < N3DS_MAX_SOUNDS; i++) {
        if (g.sounds[i].used) continue;
        if (!plat_mem_acquire(PLAT_MEM_AUDIO, need)) return PLAT_SOUND_NONE;       /* over the memory budget */
        void* mem = linearAlloc(need);                                /* [E] */
        if (!mem) { plat_mem_release(PLAT_MEM_AUDIO, need); return PLAT_SOUND_NONE; }
        memcpy(mem, data, need);
        DSP_FlushDataCache(mem, (u32)need);
        g.sounds[i].used = true;
        g.sounds[i].desc = *desc;
        g.sounds[i].data = mem;
        g.sounds[i].bytes = need;
        return (PlatSound)(i + 1);
    }
    return PLAT_SOUND_NONE;
}

void plat_audio_sound_destroy(PlatSound s)
{
    ensure();
    if (s == PLAT_SOUND_NONE || s > N3DS_MAX_SOUNDS || !g.sounds[s - 1].used) return;
    int idx = (int)s - 1;
    for (int slot = 0; slot < N3DS_VOICES; slot++)
        if (g.pool.active[slot] && !g.voices[slot].stream && g.voices[slot].sound == idx) finish(slot);
    linearFree(g.sounds[idx].data);
    plat_mem_release(PLAT_MEM_AUDIO, g.sounds[idx].bytes);
    memset(&g.sounds[idx], 0, sizeof g.sounds[idx]);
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

/* Queue samples [first, first + count) of a sound as one wave buffer. */
static void queue_segment(int slot, const Snd* snd, int bi, int first, int count, bool loop,
                          const PlatAdpcmState* adpcm_state)
{
    Voice* v = &g.voices[slot];
    ndspWaveBuf* wb = &v->wb[bi];
    size_t off;
    switch (snd->desc.format) {
        case PLAT_SND_PCM16_STEREO: off = (size_t)first * 4; break;
        case PLAT_SND_ADPCM_MONO:   off = (size_t)(first / PLAT_ADPCM_FRAME_SAMPLES) * PLAT_ADPCM_FRAME_BYTES; break;
        default:                    off = (size_t)first * 2; break;
    }
    memset(wb, 0, sizeof *wb);
    wb->data_vaddr = (const u8*)snd->data + off;
    wb->nsamples = (u32)count;
    wb->looping = loop;
    if (snd->desc.format == PLAT_SND_ADPCM_MONO) {
        adpcm_from(&v->adpcm[bi], adpcm_state);
        wb->adpcm_data = &v->adpcm[bi];
    }
    ndspChnWaveBufAdd(slot, wb);
    v->queued[bi] = true;
}

PlatVoice plat_audio_play(PlatSound s, const PlatPlayParams* params)
{
    ensure();
    if (!audio_usable("play")) return PLAT_VOICE_NONE;
    if (s == PLAT_SOUND_NONE || s > N3DS_MAX_SOUNDS || !g.sounds[s - 1].used) return PLAT_VOICE_NONE;
    PlatPlayParams p;
    if (params) p = *params; else plat_audio_default_play_params(&p);
    sanitize(&p);
    PlatVoice h;
    int slot = acquire_voice(&p, &h);
    if (slot < 0) { if (g_play_logs < 3) { g_play_logs++; plat_log("audio: play of sound %u failed: no free voice", (unsigned)s); } return PLAT_VOICE_NONE; }

    const Snd* snd = &g.sounds[s - 1];
    g.voices[slot].sound = (int)s - 1;
    configure_channel(slot, &snd->desc);

    int ls, le;
    if (!plat_sound_resolve_loop(&snd->desc, p.loop, &ls, &le)) {
        queue_segment(slot, snd, 0, 0, snd->desc.num_samples, false, &snd->desc.adpcm_start);
    } else if (ls == 0) {
        queue_segment(slot, snd, 0, 0, le + 1, true, &snd->desc.adpcm_start);
    } else {                                                          /* intro once, then the loop body */
        queue_segment(slot, snd, 0, 0, ls, false, &snd->desc.adpcm_start);
        queue_segment(slot, snd, 1, ls, le + 1 - ls, true, &snd->desc.adpcm_loop);
    }
    if (g_play_logs < 3) {
        g_play_logs++;
        plat_log("audio: play sound %u -> voice %08lX slot %d rate %d samples %d",
                 (unsigned)s, (unsigned long)h, slot, snd->desc.sample_rate, snd->desc.num_samples);
    }
    return h;
}

/* Ask the reader for the next chunk and queue it in buffer bi. */
static void refill(int slot, int bi)
{
    Voice* v = &g.voices[slot];
    uint8_t* mem = v->chunks + (size_t)bi * STREAM_CHUNK;
    PlatStreamChunk ck;
    memset(&ck, 0, sizeof ck);
    v->read(v->user, mem, STREAM_CHUNK, &ck);

    if (!plat_stream_chunk_valid(v->sdesc.format, &ck, STREAM_CHUNK)) { v->eof = true; return; }
    if (ck.bytes == 0) { if (ck.end) v->eof = true; return; }

    ndspWaveBuf* wb = &v->wb[bi];
    memset(wb, 0, sizeof *wb);
    wb->data_vaddr = mem;
    wb->nsamples = (u32)plat_audio_chunk_samples(v->sdesc.format, ck.bytes);
    if (v->sdesc.format == PLAT_SND_ADPCM_MONO) {
        /* The very first chunk starts from the description's state; later chunks continue
         * on their own unless the reader says the stream jumped ([D]). */
        const PlatAdpcmState* st = ck.reset_state ? &ck.state : (!v->got_first ? &v->sdesc.adpcm_start : NULL);
        if (st) { adpcm_from(&v->adpcm[bi], st); wb->adpcm_data = &v->adpcm[bi]; }
    }
    DSP_FlushDataCache(mem, (u32)ck.bytes);                           /* [E] */
    ndspChnWaveBufAdd(slot, wb);
    v->queued[bi] = true;
    v->got_first = true;
    if (ck.end) v->eof = true;
}

PlatVoice plat_audio_stream_start(const PlatSoundDesc* desc, PlatStreamRead read, void* user,
                                  const PlatPlayParams* params)
{
    ensure();
    if (!audio_usable("stream start")) return PLAT_VOICE_NONE;
    if (!desc || !read) return PLAT_VOICE_NONE;
    PlatSoundDesc fmt = *desc;
    fmt.num_samples = 1;
    fmt.loop = false;
    if (plat_sound_validate(&fmt, plat_sound_bytes_needed(&fmt)) != PLAT_SND_OK) return PLAT_VOICE_NONE;

    PlatPlayParams p;
    if (params) p = *params; else plat_audio_default_play_params(&p);
    sanitize(&p);
    PlatVoice h;
    int slot = acquire_voice(&p, &h);
    if (slot < 0) return PLAT_VOICE_NONE;

    Voice* v = &g.voices[slot];
    if (!plat_mem_acquire(PLAT_MEM_AUDIO, (size_t)STREAM_BUFS * STREAM_CHUNK)) { plat_voicepool_release(&g.pool, slot); return PLAT_VOICE_NONE; }
    v->chunks = (uint8_t*)linearAlloc((size_t)STREAM_BUFS * STREAM_CHUNK);
    if (!v->chunks) { plat_mem_release(PLAT_MEM_AUDIO, (size_t)STREAM_BUFS * STREAM_CHUNK); plat_voicepool_release(&g.pool, slot); return PLAT_VOICE_NONE; }
    v->stream = true;
    v->sdesc = fmt;
    v->read = read;
    v->user = user;
    configure_channel(slot, &fmt);
    for (int i = 0; i < STREAM_BUFS && !v->eof; i++) refill(slot, i);
    return h;
}

void plat_audio_voice_stop(PlatVoice v)
{
    int slot = live_slot(v);
    if (slot >= 0) finish(slot);
}

void plat_audio_voice_pause(PlatVoice v, bool paused)
{
    int slot = live_slot(v);
    if (slot < 0) return;
    g.voices[slot].paused = paused;
    ndspChnSetPaused(slot, paused);
}

void plat_audio_voice_set_volume(PlatVoice v, float volume)
{
    int slot = live_slot(v);
    if (slot < 0) return;
    g.voices[slot].params.volume = volume;
    sanitize(&g.voices[slot].params);
    apply_mix(slot);
}

void plat_audio_voice_set_pan(PlatVoice v, float pan)
{
    int slot = live_slot(v);
    if (slot < 0) return;
    g.voices[slot].params.pan = pan;
    sanitize(&g.voices[slot].params);
    apply_mix(slot);
}

void plat_audio_voice_set_pitch(PlatVoice v, float pitch)
{
    int slot = live_slot(v);
    if (slot < 0) return;
    g.voices[slot].params.pitch = pitch;
    sanitize(&g.voices[slot].params);
    apply_rate(slot);
}

bool plat_audio_voice_is_playing(PlatVoice v)
{
    return live_slot(v) >= 0;
}

static void remix_all(void)
{
    for (int slot = 0; slot < N3DS_VOICES; slot++)
        if (g.pool.active[slot]) apply_mix(slot);
}

void plat_audio_set_master_volume(float volume)
{
    ensure();
    g.master = volume >= 0.0f ? (volume > 1.0f ? 1.0f : volume) : 0.0f;
    remix_all();
}

void plat_audio_set_bus_volume(PlatAudioBus bus, float volume)
{
    ensure();
    if ((unsigned)bus >= (unsigned)PLAT_BUS_COUNT) return;
    g.bus[bus] = volume >= 0.0f ? (volume > 1.0f ? 1.0f : volume) : 0.0f;
    remix_all();
}

/* ----------------------------------------------------------------- update */
void plat_audio_update(void)
{
    ensure();
    if (!g_available) return;
    for (int slot = 0; slot < N3DS_VOICES; slot++) {
        if (!g.pool.active[slot]) continue;
        Voice* v = &g.voices[slot];

        if (v->fresh) { v->fresh = false; continue; }   /* give the DSP one frame to start before judging */
        if (v->paused) continue;

        if (v->stream) {
            bool any_queued = false;
            for (int i = 0; i < STREAM_BUFS; i++) {
                if (v->queued[i] && v->wb[i].status == NDSP_WBUF_DONE) v->queued[i] = false;
                if (!v->queued[i] && !v->eof) refill(slot, i);
                any_queued = any_queued || v->queued[i];
            }
            if (v->eof && !any_queued) finish(slot);
        } else if (!ndspChnIsPlaying(slot)) {
            finish(slot);
        }
    }
}
