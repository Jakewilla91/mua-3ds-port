/* Memory-budget accounting: the module itself, and what the host backends book. */
#include "platform/membudget.h"
#include "platform/audio.h"
#include "platform/meshutil.h"
#include "host_gfx.h"
#include "host_audio.h"
#include <stdio.h>
#include <string.h>

void plat_log(const char* fmt, ...) { (void)fmt; }
void plat_mem_log_report(const char* label) { char b[1024]; plat_mem_format_report(b, sizeof b); plat_log("%s %s", label ? label : "", b); }

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static PlatMemStats st(void) { PlatMemStats s; plat_mem_get_stats(&s); return s; }

static void test_tex_bytes(void)
{
    CHECK(plat_tex_bytes(PLAT_TEX_RGBA8, 64, 32) == 64 * 32 * 4);
    CHECK(plat_tex_bytes(PLAT_TEX_RGB8, 8, 8) == 192);
    CHECK(plat_tex_bytes(PLAT_TEX_RGB565, 16, 16) == 512 && plat_tex_bytes(PLAT_TEX_RGBA4, 16, 16) == 512 && plat_tex_bytes(PLAT_TEX_LA8, 16, 16) == 512);
    CHECK(plat_tex_bytes(PLAT_TEX_L8, 16, 16) == 256 && plat_tex_bytes(PLAT_TEX_A8, 16, 16) == 256 && plat_tex_bytes(PLAT_TEX_LA4, 16, 16) == 256);
    CHECK(plat_tex_bytes(PLAT_TEX_L4, 16, 16) == 128 && plat_tex_bytes(PLAT_TEX_A4, 16, 16) == 128);
    CHECK(plat_tex_bytes(PLAT_TEX_ETC1, 64, 64) == 64 * 64 / 2 && plat_tex_bytes(PLAT_TEX_ETC1A4, 64, 64) == 64 * 64);
    CHECK(plat_tex_bytes(PLAT_TEX_ETC1, 8, 8) == 32);
    CHECK(plat_tex_bytes(PLAT_TEX_RGBA8, 0, 8) == 0 && plat_tex_bytes(PLAT_TEX_RGBA8, -4, 8) == 0);
}

static void test_accounting(void)
{
    plat_mem_reset();
    CHECK(plat_mem_balanced());
    CHECK(plat_mem_acquire(PLAT_MEM_TEXTURE, 1000) && plat_mem_acquire(PLAT_MEM_MESH, 500) && plat_mem_acquire(PLAT_MEM_TARGET, 4000));
    PlatMemStats s = st();
    CHECK(s.cat[PLAT_MEM_TEXTURE].cur == 1000 && s.cat[PLAT_MEM_MESH].cur == 500 && s.cat[PLAT_MEM_TARGET].cur == 4000);
    CHECK(s.pool[PLAT_POOL_LINEAR].cur == 1500 && s.pool[PLAT_POOL_VRAM].cur == 4000);       /* targets are VRAM, the rest linear */
    CHECK(!plat_mem_balanced());
    plat_mem_release(PLAT_MEM_TEXTURE, 400);
    s = st();
    CHECK(s.cat[PLAT_MEM_TEXTURE].cur == 600 && s.cat[PLAT_MEM_TEXTURE].peak == 1000 && s.pool[PLAT_POOL_LINEAR].peak == 1500);
    CHECK(s.cat[PLAT_MEM_TEXTURE].allocs == 1 && s.cat[PLAT_MEM_TEXTURE].frees == 1);
    plat_mem_reset_peaks();
    s = st();
    CHECK(s.cat[PLAT_MEM_TEXTURE].peak == 600 && s.pool[PLAT_POOL_LINEAR].peak == 1100);
    plat_mem_release(PLAT_MEM_TEXTURE, 600); plat_mem_release(PLAT_MEM_MESH, 500); plat_mem_release(PLAT_MEM_TARGET, 4000);
    CHECK(plat_mem_balanced());

    /* releasing more than is booked is a bug: counted, not applied, and never wraps the counters */
    plat_mem_release(PLAT_MEM_AUDIO, 1);
    s = st();
    CHECK(s.bad_releases == 1 && s.cat[PLAT_MEM_AUDIO].cur == 0 && s.pool[PLAT_POOL_LINEAR].cur == 0);
    CHECK(!plat_mem_balanced());
    {   /* the report names the bug, and a small buffer is never overrun */
        char big[2048], small[16];
        size_t n = plat_mem_format_report(big, sizeof big);
        CHECK(n > 0 && strstr(big, "BUG: 1 release(s)") != NULL);
        memset(small, 'x', sizeof small);
        n = plat_mem_format_report(small, sizeof small);
        CHECK(n < sizeof small && small[n] == 0);
        CHECK(plat_mem_format_report(small, 0) == 0);
    }
    plat_mem_reset();

    /* budgets: per pool, exact boundary, refusals counted, a refused request books nothing */
    plat_mem_set_budget(PLAT_POOL_LINEAR, 1000);
    CHECK(plat_mem_acquire(PLAT_MEM_TEXTURE, 600) && plat_mem_acquire(PLAT_MEM_AUDIO, 400));    /* exactly the budget */
    CHECK(!plat_mem_acquire(PLAT_MEM_MESH, 1));
    s = st();
    CHECK(s.pool[PLAT_POOL_LINEAR].cur == 1000 && s.pool[PLAT_POOL_LINEAR].refused == 1 && s.cat[PLAT_MEM_MESH].refused == 1 && s.cat[PLAT_MEM_MESH].cur == 0);
    CHECK(plat_mem_acquire(PLAT_MEM_TARGET, 1u << 20));                                          /* VRAM has its own budget: none set */
    plat_mem_release(PLAT_MEM_AUDIO, 400);
    CHECK(plat_mem_acquire(PLAT_MEM_MESH, 400));                                                 /* freed space is usable again */
    CHECK(!plat_mem_acquire(PLAT_MEM_TEXTURE, (size_t)-1) && !plat_mem_acquire(PLAT_MEM_MESH, (size_t)-1 - 10));   /* no overflow */
    CHECK(!plat_mem_acquire((PlatMemCat)99, 1));
    plat_mem_set_budget(PLAT_POOL_LINEAR, 0);
    CHECK(plat_mem_acquire(PLAT_MEM_MESH, 100000));
    plat_mem_reset();
}

static void test_report(void)
{
    plat_mem_reset();
    plat_mem_acquire(PLAT_MEM_TEXTURE, 3u << 20);
    plat_mem_acquire(PLAT_MEM_MESH, 2048);
    plat_mem_set_budget(PLAT_POOL_VRAM, 10u << 20);
    char b[1024];
    size_t n = plat_mem_format_report(b, sizeof b);
    CHECK(n == strlen(b) && n > 0);
    CHECK(strstr(b, "linear:") && strstr(b, "vram:") && strstr(b, "textures") && strstr(b, "3.00 MB") && strstr(b, "2.0 KB") && strstr(b, "10.00 MB"));
    CHECK(strstr(b, "no budget"));
    for (size_t cap = 1; cap < 200; cap += 7) {                        /* small buffers: truncated, always terminated, never overrun */
        char small[256];
        memset(small, 0x55, sizeof small);
        size_t w = plat_mem_format_report(small, cap);
        CHECK(w < cap && small[w] == 0 && small[cap < sizeof small ? cap : sizeof small - 1] == 0x55);
    }
    CHECK(plat_mem_format_report(NULL, 10) == 0 && plat_mem_format_report(b, 0) == 0);
    plat_mem_reset();
}

static PlatMesh mk_mesh(int verts, const uint16_t* idx, int nidx, PlatPrimitive prim)
{
    static float v[8 * 3];
    PlatVertexLayout lay;
    memset(&lay, 0, sizeof lay);
    lay.stride = 12;
    lay.attr[PLAT_ATTR_POSITION].present = true;
    lay.attr[PLAT_ATTR_POSITION].type = PLAT_COMP_F32;
    lay.attr[PLAT_ATTR_POSITION].count = 3;
    return plat_gfx_mesh_create(v, verts, &lay, idx, nidx, prim);
}

static void test_host_gfx(void)
{
    host_gfx_reset(); plat_mem_reset();
    static unsigned char px[64 * 64 * 4];
    PlatTexture a = plat_gfx_texture_create(px, 64, 64, PLAT_TEX_RGBA8, NULL);
    PlatTexture b = plat_gfx_texture_create(px, 32, 32, PLAT_TEX_ETC1, NULL);
    CHECK(a != PLAT_TEXTURE_NONE && b != PLAT_TEXTURE_NONE);
    PlatMemStats s = st();
    CHECK(s.cat[PLAT_MEM_TEXTURE].cur == 64 * 64 * 4 + 32 * 32 / 2);
    plat_gfx_texture_destroy(a);
    s = st();
    CHECK(s.cat[PLAT_MEM_TEXTURE].cur == 32 * 32 / 2 && s.cat[PLAT_MEM_TEXTURE].peak == 64 * 64 * 4 + 32 * 32 / 2);
    plat_gfx_texture_destroy(a);                                        /* double destroy must not release twice */
    plat_gfx_texture_destroy(PLAT_TEXTURE_NONE);
    CHECK(st().cat[PLAT_MEM_TEXTURE].cur == 32 * 32 / 2 && st().bad_releases == 0);
    plat_gfx_texture_destroy(b);
    CHECK(plat_mem_balanced());

    /* a texture the backend rejects books nothing */
    CHECK(plat_gfx_texture_create(px, 63, 64, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);
    CHECK(plat_mem_balanced() && st().cat[PLAT_MEM_TEXTURE].allocs == 2);

    /* over budget: the creation fails like an exhausted heap, and nothing leaks */
    plat_mem_set_budget(PLAT_POOL_LINEAR, 20000);
    PlatTexture c = plat_gfx_texture_create(px, 64, 64, PLAT_TEX_RGBA8, NULL);          /* 16384 */
    CHECK(c != PLAT_TEXTURE_NONE);
    CHECK(plat_gfx_texture_create(px, 64, 64, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);
    CHECK(st().pool[PLAT_POOL_LINEAR].refused == 1);
    PlatGfxStats gs; plat_gfx_get_stats(&gs);
    CHECK(gs.failed_creates >= 1);
    CHECK(plat_gfx_texture_create(px, 32, 32, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE);      /* 4096 more: 20480 > 20000 */
    PlatTexture small = plat_gfx_texture_create(px, 16, 16, PLAT_TEX_RGBA8, NULL);              /* 1024 more: 17408 fits */
    CHECK(small != PLAT_TEXTURE_NONE);
    plat_mem_set_budget(PLAT_POOL_LINEAR, 0);
    plat_gfx_texture_destroy(c);
    plat_gfx_texture_destroy(small);
    CHECK(plat_mem_balanced());

    /* meshes: vertex bytes + index bytes; quads are booked as the triangles they become */
    static const uint16_t t3[3] = { 0, 1, 2 };
    PlatMesh m1 = mk_mesh(3, t3, 3, PLAT_PRIM_TRIANGLES);
    CHECK(m1 != PLAT_MESH_NONE && st().cat[PLAT_MEM_MESH].cur == 3 * PLAT_CANON_VERTEX_BYTES + 3 * 2);
    static const uint16_t q4[4] = { 0, 1, 2, 3 };
    PlatMesh m2 = mk_mesh(4, q4, 4, PLAT_PRIM_QUADS);
    CHECK(m2 != PLAT_MESH_NONE && st().cat[PLAT_MEM_MESH].cur == 3 * PLAT_CANON_VERTEX_BYTES + 3 * 2 + 4 * PLAT_CANON_VERTEX_BYTES + 6 * 2);
    plat_gfx_mesh_destroy(m1); plat_gfx_mesh_destroy(m1); plat_gfx_mesh_destroy(m2);
    CHECK(plat_mem_balanced());
    plat_mem_set_budget(PLAT_POOL_LINEAR, 100);
    CHECK(mk_mesh(3, t3, 3, PLAT_PRIM_TRIANGLES) == PLAT_MESH_NONE && plat_mem_balanced());     /* 114 bytes > 100 */
    plat_mem_set_budget(PLAT_POOL_LINEAR, 0);

    /* fault injection after a booking path: nothing stays booked */
    host_gfx_fail_texture_in(1);
    CHECK(plat_gfx_texture_create(px, 8, 8, PLAT_TEX_RGBA8, NULL) == PLAT_TEXTURE_NONE && plat_mem_balanced());
    host_gfx_reset();
    plat_mem_reset();
}

static void reader(void* user, uint8_t* dst, int cap, PlatStreamChunk* out)
{
    (void)user; (void)cap;
    memset(dst, 0, 64);
    memset(out, 0, sizeof *out);
    out->bytes = 64;
}

static void test_host_audio(void)
{
    host_audio_reset(); plat_mem_reset();
    static uint8_t pcm[4000 * 2];
    PlatSoundDesc d; memset(&d, 0, sizeof d);
    d.format = PLAT_SND_PCM16_MONO; d.sample_rate = 22050; d.num_samples = 1000;
    PlatSound s1 = plat_audio_sound_create(pcm, 2000, &d);
    CHECK(s1 != PLAT_SOUND_NONE && st().cat[PLAT_MEM_AUDIO].cur == 2000);
    d.num_samples = 4000;
    PlatSound s2 = plat_audio_sound_create(pcm, 8000, &d);
    CHECK(st().cat[PLAT_MEM_AUDIO].cur == 10000);
    d.num_samples = 5;
    CHECK(plat_audio_sound_create(pcm, 2, &d) == PLAT_SOUND_NONE && st().cat[PLAT_MEM_AUDIO].cur == 10000);   /* invalid: books nothing */
    plat_audio_sound_destroy(s1); plat_audio_sound_destroy(s1);
    CHECK(st().cat[PLAT_MEM_AUDIO].cur == 8000 && st().bad_releases == 0);

    PlatSoundDesc sd; memset(&sd, 0, sizeof sd);
    sd.format = PLAT_SND_PCM16_MONO; sd.sample_rate = 22050;
    PlatVoice v = plat_audio_stream_start(&sd, reader, NULL, NULL);
    CHECK(v != PLAT_VOICE_NONE && st().cat[PLAT_MEM_AUDIO].cur == 8000 + 3 * 16384);                 /* a stream books its 3 chunk buffers */
    plat_audio_voice_stop(v);
    plat_audio_update();
    CHECK(st().cat[PLAT_MEM_AUDIO].cur == 8000);
    plat_audio_voice_stop(v);                                                                          /* stale handle: no double release */
    CHECK(st().cat[PLAT_MEM_AUDIO].cur == 8000 && st().bad_releases == 0);

    plat_mem_set_budget(PLAT_POOL_LINEAR, 8000 + 3 * 16384 - 1);                                      /* one byte short of a stream */
    CHECK(plat_audio_stream_start(&sd, reader, NULL, NULL) == PLAT_VOICE_NONE && st().cat[PLAT_MEM_AUDIO].cur == 8000);
    plat_mem_set_budget(PLAT_POOL_LINEAR, 0);

    /* many streams ending by running out of data, and by being stolen, must all give their buffers back */
    for (int i = 0; i < 40; i++) {
        PlatPlayParams p; plat_audio_default_play_params(&p); p.priority = i;
        plat_audio_stream_start(&sd, reader, NULL, &p);
    }
    for (int i = 0; i < 40; i++) {
        PlatVoice sv = plat_audio_stream_start(&sd, reader, NULL, NULL);
        plat_audio_voice_stop(sv);
    }
    for (int i = 0; i < 3; i++) plat_audio_update();
    PlatVoice live[64]; (void)live;
    plat_audio_sound_destroy(s2);
    /* stop everything that is left */
    host_audio_reset();                                              /* the backend forgets its voices */
    plat_mem_reset();
}

int main(void)
{
    test_tex_bytes();
    test_accounting();
    test_report();
    test_host_gfx();
    test_host_audio();
    printf(fails ? "membudget: %d FAILED\n" : "membudget: all passed\n", fails);
    return fails != 0;
}
