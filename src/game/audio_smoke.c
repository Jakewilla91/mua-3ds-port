#include "audio_smoke.h"
#include "platform/platform.h"
#include "platform/audio.h"
#include "audio_probe.h"     /* generated: tools/assetconv/gen_audio_probe.py */
#include <math.h>
#include <string.h>

#define CYCLE_SEC 16.0f
#define LOG_CYCLES 2         /* only the first cycles write log lines */
#define STREAM_LOOPS 86      /* 86 * 560 samples at 32 kHz = 1.5 s */

static PlatSound g_beep, g_loop_snd;
static PlatVoice g_loop_voice, g_stream_l, g_stream_r;
static float g_t;
static int   g_cycle;
static unsigned g_done;      /* bit per event, cleared at each cycle start */

typedef struct { int pos; int loops_left; bool started; } StreamSrc;
static StreamSrc g_src_l, g_src_r;

static bool logging(void) { return g_cycle < LOG_CYCLES; }

static void make_adpcm_desc(PlatSoundDesc* d, const int16_t* coefs)
{
    memset(d, 0, sizeof *d);
    d->format = PLAT_SND_ADPCM_MONO;
    d->sample_rate = AUDIO_PROBE_RATE;
    memcpy(d->adpcm_coefs, coefs, sizeof d->adpcm_coefs);
}

/* Serves the stream data over and over. Chunks end at the loop end, so every chunk after the first
 * round starts at the loop start and carries the wrap state. */
static void stream_read(void* user, uint8_t* dst, int capacity, PlatStreamChunk* out)
{
    StreamSrc* s = (StreamSrc*)user;
    const int total = (int)sizeof audio_probe_stream_data;
    memset(out, 0, sizeof *out);
    int cap = capacity & ~7;
    if (cap < 8 || s->loops_left <= 0) { out->end = s->loops_left <= 0; return; }
    int n = total - s->pos;
    if (n > cap) n = cap;
    memcpy(dst, audio_probe_stream_data + s->pos, (size_t)n);
    out->bytes = n;
    if (s->pos == 0 && s->started) {
        PlatAdpcmState wrap = AUDIO_PROBE_STREAM_WRAP_STATE;
        out->reset_state = true;
        out->state = wrap;
    }
    s->started = true;
    s->pos += n;
    if (s->pos >= total) {
        s->pos = 0;
        if (--s->loops_left == 0) out->end = true;
    }
}

static PlatVoice start_stream(StreamSrc* src, float pan)
{
    PlatSoundDesc d;
    make_adpcm_desc(&d, audio_probe_stream_coefs);
    PlatAdpcmState st = AUDIO_PROBE_STREAM_START_STATE;
    d.adpcm_start = st;
    src->pos = 0; src->loops_left = STREAM_LOOPS; src->started = false;
    PlatPlayParams pp;
    plat_audio_default_play_params(&pp);
    pp.volume = 0.5f;
    pp.pan = pan;
    return plat_audio_stream_start(&d, stream_read, src, &pp);
}

static PlatVoice play_loop(float pitch, PlatAudioBus bus)
{
    PlatPlayParams pp;
    plat_audio_default_play_params(&pp);
    pp.volume = 0.5f;
    pp.pitch = pitch;
    pp.bus = bus;
    pp.loop = PLAT_LOOP_ON;
    return plat_audio_play(g_loop_snd, &pp);
}

bool audio_smoke_init(void)
{
    /* PCM beep, as before */
    static int16_t beep[8000];
    for (int i = 0; i < 8000; i++) {
        float ph = (float)i * 440.0f / 32000.0f;
        ph -= (float)(int)ph;
        float tri = ph < 0.5f ? ph * 4.0f - 1.0f : 3.0f - ph * 4.0f;
        beep[i] = (int16_t)(tri * 12000.0f);
    }
    PlatSoundDesc d;
    memset(&d, 0, sizeof d);
    d.format = PLAT_SND_PCM16_MONO;
    d.sample_rate = 32000;
    d.num_samples = 8000;
    g_beep = plat_audio_sound_create(beep, sizeof beep, &d);

    make_adpcm_desc(&d, audio_probe_loop_coefs);
    d.num_samples = AUDIO_PROBE_LOOP_SAMPLES;
    PlatAdpcmState s0 = AUDIO_PROBE_LOOP_START_STATE, sl = AUDIO_PROBE_LOOP_LOOP_STATE;
    d.adpcm_start = s0;
    d.adpcm_loop = sl;
    d.loop = true;
    d.loop_start = AUDIO_PROBE_LOOP_START;
    d.loop_end = AUDIO_PROBE_LOOP_END;
    g_loop_snd = plat_audio_sound_create(audio_probe_loop_data, sizeof audio_probe_loop_data, &d);

    plat_log("audio_smoke: sounds beep=%u loop=%u (0 = creation failed)", (unsigned)g_beep, (unsigned)g_loop_snd);
    g_t = 0.0f; g_cycle = 0; g_done = 0;
    return g_beep != PLAT_SOUND_NONE && g_loop_snd != PLAT_SOUND_NONE;
}

#define EVENT(bit, at) if (!(g_done & (1u << (bit))) && g_t >= (at) && (g_done |= 1u << (bit), true))

void audio_smoke_update(float dt)
{
    g_t += dt;
    if (g_t >= CYCLE_SEC) { g_t -= CYCLE_SEC; g_cycle++; g_done = 0; }

    EVENT(0, 0.0f) {
        PlatPlayParams pp;
        plat_audio_default_play_params(&pp);
        pp.volume = 0.6f;
        PlatVoice v = plat_audio_play(g_beep, &pp);
        if (logging()) plat_log("audio_smoke: 0.0 beep voice %u", (unsigned)v);
    }
    EVENT(1, 2.0f) {
        g_loop_voice = play_loop(1.0f, PLAT_BUS_SFX);
        if (logging()) plat_log("audio_smoke: 2.0 adpcm loop voice %u", (unsigned)g_loop_voice);
    }
    EVENT(2, 4.0f) {
        bool before = plat_audio_voice_is_playing(g_loop_voice);
        plat_audio_voice_stop(g_loop_voice);
        if (logging()) plat_log("audio_smoke: 4.0 loop voice playing before stop %d (expect 1), after %d (expect 0)",
                                before, plat_audio_voice_is_playing(g_loop_voice));
    }
    EVENT(3, 5.0f) {
        g_stream_l = start_stream(&g_src_l, -1.0f);
        if (logging()) plat_log("audio_smoke: 5.0 stream left voice %u", (unsigned)g_stream_l);
    }
    EVENT(4, 6.8f) {
        if (logging()) plat_log("audio_smoke: 6.8 left stream playing %d (expect 0, it ended after 1.5 s)",
                                plat_audio_voice_is_playing(g_stream_l));
    }
    EVENT(5, 7.0f) {
        g_stream_r = start_stream(&g_src_r, 1.0f);
        if (logging()) plat_log("audio_smoke: 7.0 stream right voice %u", (unsigned)g_stream_r);
    }
    EVENT(6, 8.8f) {
        if (logging()) plat_log("audio_smoke: 8.8 right stream playing %d (expect 0)",
                                plat_audio_voice_is_playing(g_stream_r));
    }
    EVENT(7, 9.0f) {
        g_loop_voice = play_loop(2.0f, PLAT_BUS_SFX);
        if (logging()) plat_log("audio_smoke: 9.0 adpcm loop at pitch 2.0 voice %u", (unsigned)g_loop_voice);
    }
    EVENT(8, 10.5f) {
        plat_audio_voice_stop(g_loop_voice);
    }
    EVENT(9, 12.0f) {
        plat_audio_set_bus_volume(PLAT_BUS_MUSIC, 0.2f);
        g_loop_voice = play_loop(1.0f, PLAT_BUS_MUSIC);
        if (logging()) plat_log("audio_smoke: 12.0 adpcm loop on music bus (0.2) voice %u", (unsigned)g_loop_voice);
    }
    EVENT(10, 13.0f) {
        plat_audio_voice_stop(g_loop_voice);
        plat_audio_set_bus_volume(PLAT_BUS_MUSIC, 1.0f);
    }
}

void audio_smoke_shutdown(void)
{
    plat_audio_voice_stop(g_loop_voice);
    plat_audio_voice_stop(g_stream_l);
    plat_audio_voice_stop(g_stream_r);
    plat_audio_sound_destroy(g_beep);
    plat_audio_sound_destroy(g_loop_snd);
}
