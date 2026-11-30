#include "platform/audiocommon.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 1e-4f)

static PlatSoundDesc pcm_desc(int n)
{
    PlatSoundDesc d;
    memset(&d, 0, sizeof d);
    d.format = PLAT_SND_PCM16_MONO;
    d.sample_rate = 22050;
    d.num_samples = n;
    return d;
}

static void test_sizes(void)
{
    CHECK(plat_adpcm_bytes_for_samples(0) == 0);
    CHECK(plat_adpcm_bytes_for_samples(-5) == 0);
    CHECK(plat_adpcm_bytes_for_samples(1) == 2);      /* header + 1 byte */
    CHECK(plat_adpcm_bytes_for_samples(2) == 2);
    CHECK(plat_adpcm_bytes_for_samples(3) == 3);
    CHECK(plat_adpcm_bytes_for_samples(14) == 8);
    CHECK(plat_adpcm_bytes_for_samples(15) == 10);
    CHECK(plat_adpcm_bytes_for_samples(28) == 16);
    CHECK(plat_adpcm_bytes_for_samples(30) == 18);    /* matches the .dsp trimming in dspadpcm.py */

    PlatSoundDesc d = pcm_desc(100);
    CHECK(plat_sound_bytes_needed(&d) == 200);
    d.format = PLAT_SND_PCM16_STEREO;
    CHECK(plat_sound_bytes_needed(&d) == 400);
    d.format = PLAT_SND_ADPCM_MONO;
    CHECK(plat_sound_bytes_needed(&d) == plat_adpcm_bytes_for_samples(100));
    d.format = (PlatSoundFormat)99;
    CHECK(plat_sound_bytes_needed(&d) == 0);
    d = pcm_desc(0);
    CHECK(plat_sound_bytes_needed(&d) == 0);
}

static void test_validate(void)
{
    PlatSoundDesc d = pcm_desc(100);
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_OK);
    CHECK(plat_sound_validate(&d, 1000) == PLAT_SND_OK);
    CHECK(plat_sound_validate(&d, 199) == PLAT_SND_ERR_SIZE);

    d.format = (PlatSoundFormat)7;
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_ERR_FORMAT);
    d = pcm_desc(100); d.sample_rate = 0;
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_ERR_RATE);
    d = pcm_desc(0);
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_ERR_SAMPLES);

    /* loops */
    d = pcm_desc(100); d.loop = true; d.loop_start = 10; d.loop_end = 99;
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_OK);
    d.loop_end = 100;                                   /* one past the end */
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_ERR_LOOP);
    d.loop_start = 50; d.loop_end = 50;                 /* empty loop */
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_ERR_LOOP);
    d.loop_start = -1; d.loop_end = 50;
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_ERR_LOOP);
    d.loop = false;                                     /* loop fields ignored when looping is off */
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_OK);

    /* ADPCM */
    d = pcm_desc(100); d.format = PLAT_SND_ADPCM_MONO;
    size_t need = plat_adpcm_bytes_for_samples(100);
    CHECK(plat_sound_validate(&d, need) == PLAT_SND_OK);
    CHECK(plat_sound_validate(&d, need - 1) == PLAT_SND_ERR_SIZE);
    d.adpcm_start.predictor_scale = 0x70;               /* predictor 7: fine */
    CHECK(plat_sound_validate(&d, need) == PLAT_SND_OK);
    d.adpcm_start.predictor_scale = 0x80;               /* predictor 8: invalid */
    CHECK(plat_sound_validate(&d, need) == PLAT_SND_ERR_ADPCM_STATE);
    d.adpcm_start.predictor_scale = 0;
    d.loop = true; d.loop_start = 28; d.loop_end = 99;
    CHECK(plat_sound_validate(&d, need) == PLAT_SND_OK);
    d.loop_start = 30;                                  /* not on a frame boundary */
    CHECK(plat_sound_validate(&d, need) == PLAT_SND_ERR_LOOP_ALIGN);
    d.loop_start = 28; d.adpcm_loop.predictor_scale = 0xF0;
    CHECK(plat_sound_validate(&d, need) == PLAT_SND_ERR_ADPCM_STATE);

    /* PCM loop starts need no alignment */
    d = pcm_desc(100); d.loop = true; d.loop_start = 3; d.loop_end = 99;
    CHECK(plat_sound_validate(&d, 200) == PLAT_SND_OK);

    for (int c = PLAT_SND_OK; c <= PLAT_SND_ERR_ADPCM_STATE; c++)
        CHECK(strcmp(plat_sound_check_name((PlatSoundCheck)c), "?") != 0);
    CHECK(strcmp(plat_sound_check_name((PlatSoundCheck)99), "?") == 0);
}

static void test_chunks(void)
{
    CHECK(plat_audio_chunk_samples(PLAT_SND_PCM16_MONO, 100) == 50);
    CHECK(plat_audio_chunk_samples(PLAT_SND_PCM16_STEREO, 100) == 25);
    CHECK(plat_audio_chunk_samples(PLAT_SND_ADPCM_MONO, 16) == 28);
    CHECK(plat_audio_chunk_samples(PLAT_SND_ADPCM_MONO, 8 + 1 + 3) == 14 + 6);   /* header + 3 bytes */
    CHECK(plat_audio_chunk_samples(PLAT_SND_ADPCM_MONO, 1) == 0);                /* header byte alone */
    CHECK(plat_audio_chunk_samples(PLAT_SND_ADPCM_MONO, 0) == 0);
    CHECK(plat_audio_chunk_samples(PLAT_SND_ADPCM_MONO, -8) == 0);
    CHECK(plat_audio_chunk_samples((PlatSoundFormat)9, 64) == 0);
    /* Inverse of the whole-sound size rule. Exact except that a final frame holding an ODD
     * number of samples leaves half a byte unused, so the byte count cannot tell it from
     * the next even count and the result rounds up by one sample. */
    for (int n = 1; n < 100; n++) {
        int rem = n % PLAT_ADPCM_FRAME_SAMPLES;
        int got = plat_audio_chunk_samples(PLAT_SND_ADPCM_MONO, (int)plat_adpcm_bytes_for_samples(n));
        CHECK(got == n + (rem % 2));
    }

    PlatStreamChunk ck;
    memset(&ck, 0, sizeof ck);
    CHECK(plat_stream_chunk_valid(PLAT_SND_PCM16_MONO, &ck, 100));               /* empty is fine */
    ck.bytes = 100;
    CHECK(plat_stream_chunk_valid(PLAT_SND_PCM16_MONO, &ck, 100));
    CHECK(!plat_stream_chunk_valid(PLAT_SND_PCM16_MONO, &ck, 99));               /* over capacity */
    ck.bytes = -1;
    CHECK(!plat_stream_chunk_valid(PLAT_SND_PCM16_MONO, &ck, 100));
    ck.bytes = 3;
    CHECK(!plat_stream_chunk_valid(PLAT_SND_PCM16_MONO, &ck, 100));              /* not whole samples */
    ck.end = true;
    CHECK(plat_stream_chunk_valid(PLAT_SND_PCM16_MONO, &ck, 100));               /* ...unless it is the last chunk */
    ck.end = false; ck.bytes = 6;
    CHECK(!plat_stream_chunk_valid(PLAT_SND_PCM16_STEREO, &ck, 100));            /* stereo needs multiples of 4 */
    ck.bytes = 12;
    CHECK(plat_stream_chunk_valid(PLAT_SND_PCM16_STEREO, &ck, 100));
    ck.bytes = 12;
    CHECK(!plat_stream_chunk_valid(PLAT_SND_ADPCM_MONO, &ck, 100));              /* ADPCM needs whole 8-byte frames */
    ck.bytes = 16;
    CHECK(plat_stream_chunk_valid(PLAT_SND_ADPCM_MONO, &ck, 100));
    ck.reset_state = true; ck.state.predictor_scale = 0x75;
    CHECK(plat_stream_chunk_valid(PLAT_SND_ADPCM_MONO, &ck, 100));
    ck.state.predictor_scale = 0x85;                                             /* predictor 8 */
    CHECK(!plat_stream_chunk_valid(PLAT_SND_ADPCM_MONO, &ck, 100));
    CHECK(plat_stream_chunk_valid(PLAT_SND_PCM16_MONO, &ck, 100));               /* state is only checked for ADPCM */
    CHECK(!plat_stream_chunk_valid((PlatSoundFormat)9, &ck, 100));
}

static void test_resolve_loop(void)
{
    PlatSoundDesc d = pcm_desc(100);
    int s = -1, e = -1;

    CHECK(!plat_sound_resolve_loop(&d, PLAT_LOOP_DEFAULT, &s, &e));      /* no loop by default */
    CHECK(!plat_sound_resolve_loop(&d, PLAT_LOOP_OFF, &s, &e));
    CHECK(plat_sound_resolve_loop(&d, PLAT_LOOP_ON, &s, &e));            /* ON: whole sound */
    CHECK(s == 0 && e == 99);

    d.loop = true; d.loop_start = 20; d.loop_end = 79;
    CHECK(plat_sound_resolve_loop(&d, PLAT_LOOP_DEFAULT, &s, &e));
    CHECK(s == 20 && e == 79);
    CHECK(plat_sound_resolve_loop(&d, PLAT_LOOP_ON, &s, &e));
    CHECK(s == 20 && e == 79);
    CHECK(!plat_sound_resolve_loop(&d, PLAT_LOOP_OFF, &s, &e));          /* OFF beats the sound's own loop */

    d.loop_start = 90; d.loop_end = 10;                                  /* unusable points fall back to whole */
    CHECK(plat_sound_resolve_loop(&d, PLAT_LOOP_DEFAULT, &s, &e));
    CHECK(s == 0 && e == 99);
}

static void test_gain_math(void)
{
    float l, r;
    plat_audio_pan_gains(1.0f, 0.0f, &l, &r);
    CHECK(NEAR(l, 0.70710678f) && NEAR(r, 0.70710678f));
    plat_audio_pan_gains(1.0f, -1.0f, &l, &r);
    CHECK(NEAR(l, 1.0f) && NEAR(r, 0.0f));
    plat_audio_pan_gains(1.0f, 1.0f, &l, &r);
    CHECK(NEAR(l, 0.0f) && NEAR(r, 1.0f));
    plat_audio_pan_gains(1.0f, -5.0f, &l, &r);                           /* clamped */
    CHECK(NEAR(l, 1.0f) && NEAR(r, 0.0f));
    plat_audio_pan_gains(-2.0f, 0.3f, &l, &r);                           /* negative volume -> silence */
    CHECK(NEAR(l, 0.0f) && NEAR(r, 0.0f));

    for (int i = -10; i <= 10; i++) {                                    /* constant power across the sweep */
        plat_audio_pan_gains(0.8f, i / 10.0f, &l, &r);
        CHECK(NEAR(l * l + r * r, 0.64f));
    }
    plat_audio_pan_gains(0.5f, -0.5f, &l, &r);
    CHECK(l > r);                                                        /* left of center favors left */

    CHECK(NEAR(plat_audio_effective_volume(1.0f, 0.5f, 0.5f), 0.25f));
    CHECK(NEAR(plat_audio_effective_volume(0.0f, 1.0f, 1.0f), 0.0f));
    CHECK(NEAR(plat_audio_effective_volume(1.0f, -1.0f, 1.0f), 0.0f));
}

static void test_pool_basics(void)
{
    PlatVoicePool p;
    uint32_t h[4];
    int stolen, slot[4];

    CHECK(!plat_voicepool_init(&p, 0));
    CHECK(!plat_voicepool_init(&p, PLAT_VOICEPOOL_MAX + 1));
    CHECK(plat_voicepool_init(&p, 4));
    CHECK(plat_voicepool_active_count(&p) == 0);

    for (int i = 0; i < 4; i++) {
        slot[i] = plat_voicepool_acquire(&p, 0, &h[i], &stolen);
        CHECK(slot[i] == i && !stolen && h[i] != 0);
        CHECK(plat_voicepool_lookup(&p, h[i]) == i);
    }
    CHECK(plat_voicepool_active_count(&p) == 4);
    for (int i = 0; i < 4; i++)
        for (int j = i + 1; j < 4; j++) CHECK(h[i] != h[j]);

    plat_voicepool_release(&p, 2);                                       /* frees the slot, kills its handle */
    CHECK(plat_voicepool_lookup(&p, h[2]) == -1);
    CHECK(plat_voicepool_active_count(&p) == 3);
    plat_voicepool_release(&p, 2);                                       /* double release is harmless */
    CHECK(plat_voicepool_active_count(&p) == 3);

    uint32_t again;
    int s = plat_voicepool_acquire(&p, 0, &again, &stolen);              /* reuses slot 2 with a new handle */
    CHECK(s == 2 && !stolen && again != h[2]);
    CHECK(plat_voicepool_lookup(&p, h[2]) == -1);                        /* the old handle stays dead */
    CHECK(plat_voicepool_lookup(&p, again) == 2);

    CHECK(plat_voicepool_lookup(&p, 0) == -1);                           /* garbage handles */
    CHECK(plat_voicepool_lookup(&p, 0xFFFFFFFFu) == -1);
    CHECK(plat_voicepool_lookup(&p, (1u << 8) | 9u) == -1);              /* slot out of range */
    plat_voicepool_release(&p, -1);                                      /* out-of-range release is ignored */
    plat_voicepool_release(&p, 99);
    CHECK(plat_voicepool_active_count(&p) == 4);
}

static void test_pool_stealing(void)
{
    PlatVoicePool p;
    uint32_t h[3], n;
    int stolen;

    plat_voicepool_init(&p, 3);
    plat_voicepool_acquire(&p, 5, &h[0], &stolen);                       /* slot 0, high priority, oldest */
    plat_voicepool_acquire(&p, 1, &h[1], &stolen);                       /* slot 1, low priority */
    plat_voicepool_acquire(&p, 1, &h[2], &stolen);                       /* slot 2, low priority, newer */

    CHECK(plat_voicepool_acquire(&p, 0, &n, &stolen) == -1);             /* outranked by everyone: dropped */
    CHECK(plat_voicepool_lookup(&p, h[1]) == 1 && plat_voicepool_lookup(&p, h[2]) == 2);

    int s = plat_voicepool_acquire(&p, 1, &n, &stolen);                  /* ties steal the OLDEST of the lowest */
    CHECK(s == 1 && stolen == 1);
    CHECK(plat_voicepool_lookup(&p, h[1]) == -1);                        /* victim's handle went stale */
    CHECK(plat_voicepool_lookup(&p, n) == 1);
    CHECK(plat_voicepool_lookup(&p, h[0]) == 0 && plat_voicepool_lookup(&p, h[2]) == 2);

    uint32_t n2;
    s = plat_voicepool_acquire(&p, 9, &n2, &stolen);                     /* now slot 2 is oldest of the lowest */
    CHECK(s == 2 && stolen == 1);
    CHECK(plat_voicepool_lookup(&p, h[2]) == -1);

    /* Priorities now: slot0 = 5, slot1 = 1 (from the tie steal above), slot2 = 9. */
    uint32_t n3;
    s = plat_voicepool_acquire(&p, 9, &n3, &stolen);                     /* lowest is slot 1 (pri 1) */
    CHECK(s == 1 && stolen == 1);
    CHECK(plat_voicepool_lookup(&p, n) == -1);                           /* the earlier newcomer was stolen in turn */
    CHECK(plat_voicepool_lookup(&p, h[0]) == 0);                         /* the pri-5 voice survives while a lower one exists */

    /* Priorities now: slot0 = 5, slot1 = 9, slot2 = 9, so slot 0 is the lowest. */
    uint32_t n4;
    s = plat_voicepool_acquire(&p, 9, &n4, &stolen);
    CHECK(s == 0 && stolen == 1);
    CHECK(plat_voicepool_lookup(&p, h[0]) == -1);
    CHECK(plat_voicepool_active_count(&p) == 3);

    plat_voicepool_release(&p, 1);                                       /* a free slot always beats stealing */
    uint32_t n5;
    s = plat_voicepool_acquire(&p, 0, &n5, &stolen);
    CHECK(s == 1 && !stolen);
    CHECK(plat_voicepool_lookup(&p, n2) == 2 && plat_voicepool_lookup(&p, n4) == 0);
    CHECK(plat_voicepool_lookup(&p, n3) == -1);                          /* released voice's handle is dead */
}

static void test_pool_generation_wrap(void)
{
    PlatVoicePool p;
    uint32_t h, prev = 0;
    int stolen;
    plat_voicepool_init(&p, 1);
    p.generation[0] = 0xFFFFFEu;                                         /* force a wrap */
    for (int i = 0; i < 4; i++) {
        int s = plat_voicepool_acquire(&p, 0, &h, &stolen);
        CHECK(s == 0 && h != 0 && h != prev);
        CHECK((h >> 8) != 0);                                            /* generation never 0 */
        CHECK(plat_voicepool_lookup(&p, h) == 0);
        if (prev) CHECK(plat_voicepool_lookup(&p, prev) == -1);
        prev = h;
        plat_voicepool_release(&p, 0);
    }
}

int main(void)
{
    test_sizes();
    test_validate();
    test_chunks();
    test_resolve_loop();
    test_gain_math();
    test_pool_basics();
    test_pool_stealing();
    test_pool_generation_wrap();

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("audiocommon: all checks passed\n");
    return 0;
}
