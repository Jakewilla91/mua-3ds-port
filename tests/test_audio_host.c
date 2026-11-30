/* Tests the public audio interface through the host backend. */
#include "platform/audio.h"
#include "platform/audiocommon.h"
#include "host_audio.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static uint8_t g_pcm[4000 * 2];      /* silent PCM, big enough for every test sound */

static PlatSoundDesc pcm_desc(int samples, int rate)
{
    PlatSoundDesc d;
    memset(&d, 0, sizeof d);
    d.format = PLAT_SND_PCM16_MONO;
    d.sample_rate = rate;
    d.num_samples = samples;
    return d;
}

static PlatSound make_sound(int samples, int rate, bool loop, int ls, int le)
{
    PlatSoundDesc d = pcm_desc(samples, rate);
    d.loop = loop; d.loop_start = ls; d.loop_end = le;
    return plat_audio_sound_create(g_pcm, (size_t)samples * 2, &d);
}

static void run(int updates) { for (int i = 0; i < updates; i++) plat_audio_update(); }

static HostAudioStats stats(void) { HostAudioStats s; host_audio_get_stats(&s); return s; }

/* ---- stream readers ---- */
typedef struct { int chunks_left; int chunk_bytes; int calls; } Reader;

static void reader_pcm(void* user, uint8_t* dst, int cap, PlatStreamChunk* out)
{
    Reader* r = (Reader*)user;
    r->calls++;
    memset(out, 0, sizeof *out);
    if (r->chunks_left <= 0) { out->end = true; return; }
    int n = r->chunk_bytes < cap ? r->chunk_bytes : cap;
    memset(dst, 0, (size_t)n);
    out->bytes = n;
    if (--r->chunks_left == 0) out->end = true;
}

static void reader_starved(void* user, uint8_t* dst, int cap, PlatStreamChunk* out)
{
    (void)dst; (void)cap;
    ++*(int*)user;
    memset(out, 0, sizeof *out);                /* bytes = 0, not end: nothing ready yet */
}

static void reader_odd(void* user, uint8_t* dst, int cap, PlatStreamChunk* out)
{
    (void)user; (void)cap;
    memset(dst, 0, 8);
    memset(out, 0, sizeof *out);
    out->bytes = 3;                             /* not a whole PCM16 sample frame, and not the end */
}

static void reader_adpcm_bad_state(void* user, uint8_t* dst, int cap, PlatStreamChunk* out)
{
    (void)user; (void)cap;
    memset(dst, 0, 8);
    memset(out, 0, sizeof *out);
    out->bytes = 8;
    out->reset_state = true;
    out->state.predictor_scale = 0x90;          /* predictor index 9 */
}

static void test_caps_and_defaults(void)
{
    host_audio_reset();
    PlatAudioCaps c;
    plat_audio_get_caps(&c);
    CHECK(c.max_voices == 24 && c.supports_adpcm && c.supports_stereo_pcm);
    CHECK(c.stream_chunk_bytes > 0 && c.stream_chunk_bytes % 8 == 0);

    PlatPlayParams p;
    plat_audio_default_play_params(&p);
    CHECK(p.volume == 1.0f && p.pan == 0.0f && p.pitch == 1.0f);
    CHECK(p.bus == PLAT_BUS_SFX && p.priority == 0 && p.loop == PLAT_LOOP_DEFAULT);
}

static void test_sound_validation(void)
{
    host_audio_reset();
    PlatSoundDesc d = pcm_desc(100, 22050);
    CHECK(plat_audio_sound_create(g_pcm, 200, &d) != PLAT_SOUND_NONE);
    CHECK(plat_audio_sound_create(g_pcm, 199, &d) == PLAT_SOUND_NONE);
    CHECK(stats().last_reject == PLAT_SND_ERR_SIZE);
    d.sample_rate = 0;
    CHECK(plat_audio_sound_create(g_pcm, 200, &d) == PLAT_SOUND_NONE);
    CHECK(stats().last_reject == PLAT_SND_ERR_RATE);
    CHECK(plat_audio_sound_create(NULL, 200, &d) == PLAT_SOUND_NONE);
    CHECK(plat_audio_sound_create(g_pcm, 200, NULL) == PLAT_SOUND_NONE);
    CHECK(stats().sounds_created == 1 && stats().sounds_rejected == 4);

    host_audio_reset();                                           /* the table has a fixed size */
    PlatSoundDesc tiny = pcm_desc(10, 8000);
    int made = 0;
    for (int i = 0; i < 300; i++) made += plat_audio_sound_create(g_pcm, 20, &tiny) != PLAT_SOUND_NONE;
    CHECK(made == 256);
}

static void test_play_and_finish(void)
{
    host_audio_reset();
    PlatSound s = make_sound(600, 6000, false, 0, 0);             /* 0.1 s */
    PlatVoice v = plat_audio_play(s, NULL);
    CHECK(v != PLAT_VOICE_NONE && plat_audio_voice_is_playing(v));
    run(4);                                                       /* 0.067 s */
    CHECK(plat_audio_voice_is_playing(v));
    run(4);                                                       /* 0.133 s */
    CHECK(!plat_audio_voice_is_playing(v));
    CHECK(stats().voices_ended == 1 && stats().active_voices == 0);

    plat_audio_voice_stop(v);                                     /* stale: counted, harmless */
    CHECK(stats().stale_handle_calls == 1);
    CHECK(plat_audio_play(PLAT_SOUND_NONE, NULL) == PLAT_VOICE_NONE);
    CHECK(plat_audio_play(999, NULL) == PLAT_VOICE_NONE);
}

static void test_looping_modes(void)
{
    host_audio_reset();
    PlatSound looped = make_sound(600, 6000, true, 100, 499);
    PlatVoice v = plat_audio_play(looped, NULL);                  /* sound's own loop */
    run(120);
    CHECK(plat_audio_voice_is_playing(v));

    PlatPlayParams off;
    plat_audio_default_play_params(&off);
    off.loop = PLAT_LOOP_OFF;                                     /* override: play once */
    PlatVoice w = plat_audio_play(looped, &off);
    run(10);
    CHECK(!plat_audio_voice_is_playing(w));
    CHECK(plat_audio_voice_is_playing(v));

    PlatSound plain = make_sound(600, 6000, false, 0, 0);
    PlatPlayParams on = off;
    on.loop = PLAT_LOOP_ON;                                       /* ON with no loop points: whole sound */
    PlatVoice x = plat_audio_play(plain, &on);
    run(120);
    CHECK(plat_audio_voice_is_playing(x));
    plat_audio_voice_stop(x);
    CHECK(!plat_audio_voice_is_playing(x));
}

static void test_pitch_and_pause(void)
{
    host_audio_reset();
    PlatSound s = make_sound(1200, 12000, false, 0, 0);           /* 0.1 s at normal speed */

    PlatPlayParams fast;
    plat_audio_default_play_params(&fast);
    fast.pitch = 2.0f;
    PlatVoice a = plat_audio_play(s, &fast);
    PlatVoice b = plat_audio_play(s, NULL);
    run(4);                                                       /* 0.067 s: 2x is done, 1x is not */
    CHECK(!plat_audio_voice_is_playing(a));
    CHECK(plat_audio_voice_is_playing(b));

    PlatVoice c = plat_audio_play(s, NULL);                       /* pause holds it in place */
    plat_audio_voice_pause(c, true);
    run(30);
    CHECK(plat_audio_voice_is_playing(c));
    plat_audio_voice_pause(c, false);
    run(8);
    CHECK(!plat_audio_voice_is_playing(c));

    PlatVoice d = plat_audio_play(s, NULL);                       /* pitch changes take effect live */
    plat_audio_voice_set_pitch(d, 0.0f);                          /* invalid: clamped, not a crash or a hang */
    run(10);
    CHECK(plat_audio_voice_is_playing(d));
    plat_audio_voice_set_pitch(d, 8.0f);
    run(3);
    CHECK(!plat_audio_voice_is_playing(d));
}

static void test_stealing(void)
{
    host_audio_reset();
    PlatSound loop = make_sound(600, 6000, true, 0, 599);
    PlatVoice h[24];
    for (int i = 0; i < 24; i++) {
        h[i] = plat_audio_play(loop, NULL);
        CHECK(h[i] != PLAT_VOICE_NONE);
    }
    CHECK(stats().active_voices == 24 && stats().peak_voices == 24);

    PlatVoice n = plat_audio_play(loop, NULL);                    /* same priority: oldest is stolen */
    CHECK(n != PLAT_VOICE_NONE);
    CHECK(!plat_audio_voice_is_playing(h[0]));
    CHECK(plat_audio_voice_is_playing(h[1]) && plat_audio_voice_is_playing(n));
    CHECK(stats().voices_stolen == 1 && stats().active_voices == 24);

    PlatPlayParams low;
    plat_audio_default_play_params(&low);
    low.priority = -1;                                            /* outranked by everything */
    CHECK(plat_audio_play(loop, &low) == PLAT_VOICE_NONE);
    CHECK(stats().voices_dropped == 1);

    PlatPlayParams high = low;
    high.priority = 5;
    PlatVoice big = plat_audio_play(loop, &high);                 /* takes the oldest priority-0 voice */
    CHECK(big != PLAT_VOICE_NONE && !plat_audio_voice_is_playing(h[1]));

    plat_audio_voice_set_volume(h[0], 0.5f);                      /* control calls on a stolen handle are ignored */
    CHECK(stats().stale_handle_calls == 1);
    CHECK(stats().active_voices == 24);
}

static void test_destroy_stops_voices(void)
{
    host_audio_reset();
    PlatSound a = make_sound(600, 6000, true, 0, 599);
    PlatSound b = make_sound(600, 6000, true, 0, 599);
    PlatVoice va = plat_audio_play(a, NULL);
    PlatVoice vb = plat_audio_play(b, NULL);
    plat_audio_sound_destroy(a);
    CHECK(!plat_audio_voice_is_playing(va));
    CHECK(plat_audio_voice_is_playing(vb));
    CHECK(plat_audio_play(a, NULL) == PLAT_VOICE_NONE);           /* destroyed handle is dead */
    plat_audio_sound_destroy(a);                                  /* double destroy is harmless */
    plat_audio_sound_destroy(PLAT_SOUND_NONE);
    plat_audio_sound_destroy(5000);
    CHECK(plat_audio_voice_is_playing(vb));
}

static void test_volume_controls_are_safe(void)
{
    host_audio_reset();
    PlatSound s = make_sound(600, 6000, true, 0, 599);
    PlatPlayParams wild;
    plat_audio_default_play_params(&wild);
    wild.volume = -3.0f; wild.pan = 9.0f; wild.pitch = -1.0f; wild.bus = (PlatAudioBus)77; wild.loop = (PlatLoopMode)42;
    PlatVoice v = plat_audio_play(s, &wild);
    CHECK(v != PLAT_VOICE_NONE);
    run(5);
    CHECK(plat_audio_voice_is_playing(v));
    plat_audio_set_master_volume(5.0f);
    plat_audio_set_master_volume(-1.0f);
    plat_audio_set_bus_volume(PLAT_BUS_MUSIC, 0.5f);
    plat_audio_set_bus_volume((PlatAudioBus)99, 1.0f);
    plat_audio_voice_set_pan(v, -7.0f);
    plat_audio_voice_set_volume(v, 0.25f);
    CHECK(plat_audio_voice_is_playing(v));
}

static void test_stream_plays_to_the_end(void)
{
    host_audio_reset();
    Reader r = { 4, 4000, 0 };                                    /* 4 chunks x 2000 samples at 8 kHz = 1 s */
    PlatSoundDesc d = pcm_desc(0, 8000);
    PlatVoice v = plat_audio_stream_start(&d, reader_pcm, &r, NULL);
    CHECK(v != PLAT_VOICE_NONE);
    run(30);                                                      /* 0.5 s */
    CHECK(plat_audio_voice_is_playing(v));
    run(32);                                                      /* 1.03 s */
    CHECK(!plat_audio_voice_is_playing(v));
    CHECK(r.calls == 4);                                          /* the end flag stops further reads */
    CHECK(stats().stream_chunks == 4 && stats().stream_underruns == 0 && stats().stream_violations == 0);
}

static void test_stream_underrun_and_recovery(void)
{
    host_audio_reset();
    int calls = 0;
    PlatSoundDesc d = pcm_desc(0, 8000);
    PlatVoice v = plat_audio_stream_start(&d, reader_starved, &calls, NULL);
    CHECK(v != PLAT_VOICE_NONE);
    run(5);
    CHECK(plat_audio_voice_is_playing(v));                        /* starved, but still alive and waiting */
    CHECK(stats().stream_underruns == 5);
    CHECK(calls >= 5);
    plat_audio_voice_stop(v);
    CHECK(!plat_audio_voice_is_playing(v));
}

static void test_stream_violations(void)
{
    host_audio_reset();
    PlatSoundDesc d = pcm_desc(0, 8000);
    PlatVoice v = plat_audio_stream_start(&d, reader_odd, NULL, NULL);
    CHECK(v != PLAT_VOICE_NONE);
    CHECK(stats().stream_violations == 1);                        /* 3 bytes is not whole PCM16 samples */
    run(2);
    CHECK(!plat_audio_voice_is_playing(v));                       /* a broken stream ends instead of hanging */

    host_audio_reset();
    PlatSoundDesc a;
    memset(&a, 0, sizeof a);
    a.format = PLAT_SND_ADPCM_MONO;
    a.sample_rate = 32000;
    PlatVoice w = plat_audio_stream_start(&a, reader_adpcm_bad_state, NULL, NULL);
    CHECK(w != PLAT_VOICE_NONE);
    CHECK(stats().stream_violations == 1);                        /* predictor index above 7 */
}

static void test_stream_start_rejects_bad_input(void)
{
    host_audio_reset();
    Reader r = { 1, 100, 0 };
    PlatSoundDesc d = pcm_desc(0, 0);                             /* rate 0 */
    CHECK(plat_audio_stream_start(&d, reader_pcm, &r, NULL) == PLAT_VOICE_NONE);
    CHECK(stats().last_reject == PLAT_SND_ERR_RATE);
    d = pcm_desc(0, 8000);
    CHECK(plat_audio_stream_start(&d, NULL, &r, NULL) == PLAT_VOICE_NONE);
    CHECK(plat_audio_stream_start(NULL, reader_pcm, &r, NULL) == PLAT_VOICE_NONE);
    d.format = (PlatSoundFormat)9;
    CHECK(plat_audio_stream_start(&d, reader_pcm, &r, NULL) == PLAT_VOICE_NONE);
    CHECK(stats().last_reject == PLAT_SND_ERR_FORMAT);

    PlatSoundDesc ok = pcm_desc(0, 8000);                         /* num_samples and loop fields are ignored */
    ok.loop = true; ok.loop_start = 50; ok.loop_end = 5;
    CHECK(plat_audio_stream_start(&ok, reader_pcm, &r, NULL) != PLAT_VOICE_NONE);
}

static void test_stream_competes_for_voices(void)
{
    host_audio_reset();
    PlatSound loop = make_sound(600, 6000, true, 0, 599);
    PlatPlayParams hi;
    plat_audio_default_play_params(&hi);
    hi.priority = 10;
    for (int i = 0; i < 24; i++) plat_audio_play(loop, &hi);
    Reader r = { 2, 100, 0 };
    PlatSoundDesc d = pcm_desc(0, 8000);
    CHECK(plat_audio_stream_start(&d, reader_pcm, &r, NULL) == PLAT_VOICE_NONE);   /* outranked: dropped */
    CHECK(r.calls == 0);                                                           /* and the reader never called */
    CHECK(stats().voices_dropped == 1);
}

int main(void)
{
    test_caps_and_defaults();
    test_sound_validation();
    test_play_and_finish();
    test_looping_modes();
    test_pitch_and_pause();
    test_stealing();
    test_destroy_stops_voices();
    test_volume_controls_are_safe();
    test_stream_plays_to_the_end();
    test_stream_underrun_and_recovery();
    test_stream_violations();
    test_stream_start_rejects_bad_input();
    test_stream_competes_for_voices();

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("audio host backend: all checks passed\n");
    return 0;
}
