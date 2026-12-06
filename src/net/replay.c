#include "net/replay.h"
#include "platform/savefile.h"      /* plat_crc32 */
#include <stdlib.h>
#include <string.h>

static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool replay_init(Replay* r, int players, int delay, uint32_t hash_interval, uint32_t cap_frames)
{
    memset(r, 0, sizeof *r);
    if (players < 2 || players > LS_MAX_PLAYERS || delay < 0 || delay > LS_MAX_DELAY) return false;
    if (cap_frames == 0 || cap_frames > REPLAY_MAX_FRAMES) return false;
    r->f = (ReplayFrame*)calloc(cap_frames, sizeof *r->f);
    if (!r->f) return false;
    r->players = players; r->delay = delay; r->hash_interval = hash_interval; r->cap = cap_frames;
    return true;
}

void replay_free(Replay* r) { free(r->f); memset(r, 0, sizeof *r); }

bool replay_add(Replay* r, const LsInput* in, bool have_hash, uint32_t hash)
{
    if (!r->f || r->frames >= r->cap) return false;
    ReplayFrame* f = &r->f[r->frames++];
    memset(f, 0, sizeof *f);
    for (int p = 0; p < r->players; p++) f->in[p] = in[p];
    f->has_hash = have_hash; f->hash = have_hash ? hash : 0;
    return true;
}

static size_t body_bytes(const Replay* r)
{
    size_t n = 0;
    for (uint32_t i = 0; i < r->frames; i++) n += (size_t)r->players * LS_INPUT_BYTES + 1 + (r->f[i].has_hash ? 4 : 0);
    return n;
}
size_t replay_encoded_size(const Replay* r) { return REPLAY_HEADER_BYTES + body_bytes(r) + REPLAY_TRAILER_BYTES; }

bool replay_encode(const Replay* r, uint8_t* out, size_t cap, size_t* n)
{
    size_t total = replay_encoded_size(r);
    if (!r->f || cap < total) return false;
    uint8_t* b = out + REPLAY_HEADER_BYTES;
    for (uint32_t i = 0; i < r->frames; i++) {
        for (int p = 0; p < r->players; p++) { lockstep_input_encode(b, &r->f[i].in[p]); b += LS_INPUT_BYTES; }
        *b++ = r->f[i].has_hash ? 1 : 0;
        if (r->f[i].has_hash) { wr32(b, r->f[i].hash); b += 4; }
    }
    memcpy(out, "MUAR", 4);
    out[4] = 1; out[5] = 0;
    out[6] = (uint8_t)r->players; out[7] = (uint8_t)r->delay;
    wr32(out + 8, r->hash_interval); wr32(out + 12, r->frames);
    wr32(out + total - REPLAY_TRAILER_BYTES, plat_crc32(out, total - REPLAY_TRAILER_BYTES));
    if (n) *n = total;
    return true;
}

ReplayStatus replay_decode(const uint8_t* d, size_t n, Replay* out)
{
    memset(out, 0, sizeof *out);
    if (n < 4 || memcmp(d, "MUAR", 4) != 0) return REPLAY_BAD_MAGIC;
    if (n < REPLAY_HEADER_BYTES + REPLAY_TRAILER_BYTES) return REPLAY_TRUNCATED;
    if (d[4] != 1 || d[5] != 0) return REPLAY_BAD_VERSION;
    int players = d[6], delay = d[7];
    uint32_t interval = rd32(d + 8), frames = rd32(d + 12);
    if (players < 2 || players > LS_MAX_PLAYERS || delay > LS_MAX_DELAY || frames == 0 || frames > REPLAY_MAX_FRAMES) return REPLAY_BAD_HEADER;
    size_t body = n - REPLAY_HEADER_BYTES - REPLAY_TRAILER_BYTES, per_min = (size_t)players * LS_INPUT_BYTES + 1;
    if (body < per_min * frames) return REPLAY_TRUNCATED;                 /* the header promises more than the file holds */
    if (plat_crc32(d, n - REPLAY_TRAILER_BYTES) != rd32(d + n - REPLAY_TRAILER_BYTES)) return REPLAY_CORRUPT;
    Replay r;
    if (!replay_init(&r, players, delay, interval, frames)) return REPLAY_BAD_HEADER;
    const uint8_t* b = d + REPLAY_HEADER_BYTES;
    const uint8_t* end = d + n - REPLAY_TRAILER_BYTES;
    for (uint32_t i = 0; i < frames; i++) {
        ReplayFrame* f = &r.f[i];
        if ((size_t)(end - b) < per_min) { replay_free(&r); return REPLAY_TRUNCATED; }
        for (int p = 0; p < players; p++) {
            if (!lockstep_input_decode(b, &f->in[p])) { replay_free(&r); return REPLAY_CORRUPT; }
            b += LS_INPUT_BYTES;
        }
        uint8_t flag = *b++;
        if (flag > 1) { replay_free(&r); return REPLAY_CORRUPT; }
        if (flag) {
            if (end - b < 4) { replay_free(&r); return REPLAY_TRUNCATED; }
            f->has_hash = true; f->hash = rd32(b); b += 4;
        }
    }
    if (b != end) { replay_free(&r); return REPLAY_CORRUPT; }                /* trailing bytes */
    r.frames = frames;
    *out = r;
    return REPLAY_OK;
}

bool replay_input(const Replay* r, uint32_t frame, int player, PlatInput* out)
{
    memset(out, 0, sizeof *out);
    if (!r->f || frame >= r->frames || player < 0 || player >= r->players) return false;
    uint32_t prev = frame ? r->f[frame - 1].in[player].held : 0;
    lockstep_input_to_plat(&r->f[frame].in[player], prev, out);
    return true;
}

static bool same_input(const LsInput* a, const LsInput* b)
{
    return a->held == b->held && a->lx == b->lx && a->ly == b->ly && a->rx == b->rx && a->ry == b->ry &&
           a->touch == b->touch && a->tx == b->tx && a->ty == b->ty;
}

bool replay_same(const Replay* a, const Replay* b, uint32_t frames, uint32_t* frame)
{
    for (uint32_t i = 0; i < frames; i++) {
        bool ok = i < a->frames && i < b->frames && a->players == b->players;
        for (int p = 0; ok && p < a->players; p++) ok = same_input(&a->f[i].in[p], &b->f[i].in[p]);
        if (ok && a->f[i].has_hash && b->f[i].has_hash) ok = a->f[i].hash == b->f[i].hash;
        if (!ok) { if (frame) *frame = i; return false; }
    }
    return true;
}

bool replay_first_divergence(const Replay* r, const uint32_t* own, uint32_t n, uint32_t* frame)
{
    uint32_t lim = n < r->frames ? n : r->frames;
    for (uint32_t i = 0; i < lim; i++)
        if (r->f[i].has_hash && r->f[i].hash != own[i]) { if (frame) *frame = i; return false; }
    return true;
}
