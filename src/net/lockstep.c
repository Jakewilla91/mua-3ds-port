#include "net/lockstep.h"
#include <math.h>
#include <string.h>

#define PKT_FIXED 18        /* first u32, count u8, ack u32, hash_valid u8, hash_frame u32, hash u32 */
#define MAX_PAYLOAD 400     /* NET_MAX_UNRELIABLE_MSG */

static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t rd32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint16_t rd16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }

static void put_input(uint8_t* p, const LsInput* in)
{
    wr32(p, in->held);
    p[4] = (uint8_t)in->lx; p[5] = (uint8_t)in->ly; p[6] = (uint8_t)in->rx; p[7] = (uint8_t)in->ry;
    p[8] = in->touch ? 1 : 0;
    wr16(p + 9, in->tx); wr16(p + 11, in->ty);
}

/* Returns false for any value a real pad could not produce. */
static bool get_input(const uint8_t* p, LsInput* in)
{
    in->held = rd32(p);
    if (in->held & ~0x0FFFu) return false;
    for (int i = 4; i < 8; i++) if ((int8_t)p[i] == -128) return false;
    if (p[8] > 1) return false;
    in->lx = (int8_t)p[4]; in->ly = (int8_t)p[5]; in->rx = (int8_t)p[6]; in->ry = (int8_t)p[7];
    in->touch = p[8];
    in->tx = rd16(p + 9); in->ty = rd16(p + 11);
    if (in->touch ? (in->tx > 319 || in->ty > 239) : (in->tx || in->ty)) return false;
    return true;
}

static int8_t stick_i8(float v)
{
    if (!(v == v)) return 0;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return (int8_t)lrintf(v * 127.0f);
}

void lockstep_input_from_plat(const PlatInput* in, LsInput* out)
{
    memset(out, 0, sizeof *out);
    out->held = in->held & 0x0FFFu;
    out->lx = stick_i8(in->lstick_x); out->ly = stick_i8(in->lstick_y);
    out->rx = stick_i8(in->rstick_x); out->ry = stick_i8(in->rstick_y);
    if (in->touch_down) {
        int x = in->touch_x < 0 ? 0 : (in->touch_x > 319 ? 319 : in->touch_x);
        int y = in->touch_y < 0 ? 0 : (in->touch_y > 239 ? 239 : in->touch_y);
        out->touch = 1; out->tx = (uint16_t)x; out->ty = (uint16_t)y;
    }
}

static void input_to_plat(const LsInput* in, uint32_t prev_held, PlatInput* out)
{
    memset(out, 0, sizeof *out);
    out->held = in->held;
    out->down = in->held & ~prev_held;
    out->lstick_x = in->lx / 127.0f; out->lstick_y = in->ly / 127.0f;
    out->rstick_x = in->rx / 127.0f; out->rstick_y = in->ry / 127.0f;
    out->touch_down = in->touch != 0;
    out->touch_x = in->tx; out->touch_y = in->ty;
}

void lockstep_input_to_plat(const LsInput* in, uint32_t prev_held, PlatInput* out) { input_to_plat(in, prev_held, out); }
void lockstep_input_encode(uint8_t out[LS_INPUT_BYTES], const LsInput* in) { put_input(out, in); }
bool lockstep_input_decode(const uint8_t in[LS_INPUT_BYTES], LsInput* out) { return get_input(in, out); }

bool lockstep_init(Lockstep* ls, const LsConfig* cfg)
{
    if (!cfg || !cfg->send) return false;
    if (cfg->num_players < 2 || cfg->num_players > LS_MAX_PLAYERS) return false;
    if (cfg->input_delay < 0 || cfg->input_delay > LS_MAX_DELAY) return false;
    if (cfg->is_host ? cfg->local_player != 0 : (cfg->local_player < 1 || cfg->local_player >= cfg->num_players)) return false;
    memset(ls, 0, sizeof *ls);
    ls->cfg = *cfg;
    uint32_t d1 = (uint32_t)cfg->input_delay + 1;       /* frames 0..D run on neutral input everywhere */
    ls->bundles = d1;
    ls->next_local = d1;
    ls->acked_in = d1;
    for (int p = 0; p < LS_MAX_PLAYERS; p++) { ls->next_in[p] = d1; ls->acked_bundle[p] = d1; }
    ls->status = LS_RUNNING;
    return true;
}

static void fail(Lockstep* ls, LsFailure why, uint32_t frame, int player)
{
    if (ls->status == LS_FAILED) return;
    ls->status = LS_FAILED;
    ls->failure = why;
    ls->failed_frame = frame;
    ls->failed_player = player;
    if (why == LS_FAIL_DESYNC && ls->cfg.on_desync) ls->cfg.on_desync(ls->cfg.cb_user, frame, player);
}

/* ------------------------------------------------------------------ hashes */
static void check_hashes(Lockstep* ls)
{
    for (int p = 0; p < ls->cfg.num_players; p++) {
        if (p == ls->cfg.local_player) continue;
        if (!ls->cfg.is_host && p != 0) continue;           /* a client only hears the host's hash */
        if (ls->cfg.is_host && p == 0) continue;
        if (!ls->peer_hash[p].valid || ls->peer_hash[p].checked) continue;
        uint32_t f = ls->peer_hash[p].frame;
        int slot = (int)(f % LS_HASH_RING);
        if (!ls->own_hash[slot].set || ls->own_hash[slot].frame != f) continue;     /* not reached yet, or too old */
        ls->peer_hash[p].checked = true;
        if (ls->own_hash[slot].value != ls->peer_hash[p].value) { fail(ls, LS_FAIL_DESYNC, f, p); return; }
    }
}

static void note_peer_hash(Lockstep* ls, int player, bool valid, uint32_t frame, uint32_t value)
{
    if (!valid) return;
    if (ls->peer_hash[player].valid && ls->peer_hash[player].frame == frame && ls->peer_hash[player].value == value) return;
    if (ls->peer_hash[player].valid && frame < ls->peer_hash[player].frame) return;     /* older than what we hold */
    ls->peer_hash[player].valid = true;
    ls->peer_hash[player].checked = false;
    ls->peer_hash[player].frame = frame;
    ls->peer_hash[player].value = value;
    check_hashes(ls);
}

/* ------------------------------------------------------------------ host sequencing */
static uint32_t min_acked(const Lockstep* ls)
{
    uint32_t m = ls->bundles;
    for (int p = 1; p < ls->cfg.num_players; p++) if (ls->acked_bundle[p] < m) m = ls->acked_bundle[p];
    return m;
}

static void host_advance(Lockstep* ls)
{
    for (;;) {
        uint32_t f = ls->bundles;
        if (f - min_acked(ls) >= LS_WINDOW) return;                  /* a client is too far behind: wait */
        for (int p = 0; p < ls->cfg.num_players; p++) if (ls->next_in[p] <= f) return;
        for (int p = 0; p < ls->cfg.num_players; p++) ls->bundle[f % LS_WINDOW][p] = ls->inp[p][f % LS_WINDOW];
        ls->bundles++;
    }
}

bool lockstep_ready(const Lockstep* ls) { return ls->status == LS_FAILED || ls->bundles > ls->frame; }
LsStatus lockstep_status(const Lockstep* ls) { return ls->status; }
LsFailure lockstep_failure(const Lockstep* ls, uint32_t* frame, int* player)
{
    if (frame) *frame = ls->failed_frame;
    if (player) *player = ls->failed_player;
    return ls->failure;
}

bool lockstep_player_input(const Lockstep* ls, int player, PlatInput* out)
{
    memset(out, 0, sizeof *out);
    if (player < 0 || player >= ls->cfg.num_players) return false;
    if (ls->status == LS_FAILED || ls->bundles <= ls->frame) return true;      /* in the game, but neutral */
    input_to_plat(&ls->bundle[ls->frame % LS_WINDOW][player], ls->prev[player].held, out);
    return true;
}

bool lockstep_end_frame(Lockstep* ls, const LsInput* live, bool have_hash, uint32_t hash)
{
    uint32_t f = ls->frame;
    if (have_hash && ls->cfg.hash_interval && f % ls->cfg.hash_interval == 0) {
        int slot = (int)(f % LS_HASH_RING);
        ls->own_hash[slot].set = true; ls->own_hash[slot].frame = f; ls->own_hash[slot].value = hash;
        check_hashes(ls);
    }
    if (ls->bundles > f) for (int p = 0; p < ls->cfg.num_players; p++) ls->prev[p] = ls->bundle[f % LS_WINDOW][p];
    ls->frame = f + 1;
    if (ls->status == LS_FAILED) return false;

    int me = ls->cfg.local_player;
    if (ls->next_local - (ls->cfg.is_host ? ls->bundles : ls->acked_in) >= LS_WINDOW) {
        fail(ls, LS_FAIL_OVERFLOW, f, me);
        return false;
    }
    ls->inp[me][ls->next_local % LS_WINDOW] = *live;
    ls->next_local++;
    if (ls->cfg.is_host) { ls->next_in[0] = ls->next_local; host_advance(ls); }
    return ls->status != LS_FAILED;
}

/* ------------------------------------------------------------------ wire */
static int max_frames_per_packet(const Lockstep* ls, int per_frame_bytes)
{
    int n = (MAX_PAYLOAD - PKT_FIXED) / per_frame_bytes;
    (void)ls;
    return n > LS_WINDOW ? LS_WINDOW : n;
}

static void put_fixed(const Lockstep* ls, uint8_t* b, uint32_t first, int count, uint32_t ack)
{
    wr32(b, first);
    b[4] = (uint8_t)count;
    wr32(b + 5, ack);
    /* newest own hash we hold */
    bool have = false;
    uint32_t hf = 0, hv = 0;
    for (int i = 0; i < LS_HASH_RING; i++)
        if (ls->own_hash[i].set && (!have || ls->own_hash[i].frame > hf)) { have = true; hf = ls->own_hash[i].frame; hv = ls->own_hash[i].value; }
    b[9] = have ? 1 : 0;
    wr32(b + 10, hf);
    wr32(b + 14, hv);
}

static void send_msg(Lockstep* ls, int peer, uint8_t ch, const uint8_t* b, size_t n)
{
    ls->stat_msgs_out++;
    ls->cfg.send(ls->cfg.send_user, peer, ch, b, n);
}

void lockstep_update(Lockstep* ls, uint64_t now_ms)
{
    if (!ls->progress_init) { ls->progress_init = true; ls->progress_frame = ls->frame; ls->progress_ms = now_ms; }
    if (ls->status != LS_FAILED) {
        if (ls->frame != ls->progress_frame || lockstep_ready(ls)) {
            ls->progress_frame = ls->frame;
            ls->progress_ms = now_ms;
            if (ls->status == LS_STALLED) ls->status = LS_RUNNING;
        } else if (ls->cfg.stall_ms && now_ms - ls->progress_ms >= ls->cfg.stall_ms && ls->status == LS_RUNNING) {
            ls->status = LS_STALLED;
            ls->stat_stalls++;
        }
    }
    if (ls->status == LS_FAILED) return;

    uint32_t resend = ls->cfg.resend_ms ? ls->cfg.resend_ms : 20;
    uint8_t buf[MAX_PAYLOAD];
    if (!ls->cfg.is_host) {
        uint32_t first = ls->acked_in;
        int count = (int)(ls->next_local - first);
        int maxn = max_frames_per_packet(ls, LS_INPUT_BYTES);
        if (count > maxn) count = maxn;
        uint32_t end = first + (uint32_t)count, ack = ls->bundles;
        bool changed = !ls->sent_once[0] || first != ls->last_first[0] || end != ls->last_end[0] || ack != ls->last_ack[0];
        if (!changed && !(count > 0 && now_ms - ls->last_send_ms[0] >= resend)) return;
        put_fixed(ls, buf, first, count, ack);
        for (int i = 0; i < count; i++) put_input(buf + PKT_FIXED + i * LS_INPUT_BYTES, &ls->inp[ls->cfg.local_player][(first + (uint32_t)i) % LS_WINDOW]);
        send_msg(ls, 0, LS_CH_INPUT, buf, (size_t)(PKT_FIXED + count * LS_INPUT_BYTES));
        ls->sent_once[0] = true; ls->last_first[0] = first; ls->last_end[0] = end; ls->last_ack[0] = ack; ls->last_send_ms[0] = now_ms;
        return;
    }
    int per = ls->cfg.num_players * LS_INPUT_BYTES;
    int maxn = max_frames_per_packet(ls, per);
    for (int p = 1; p < ls->cfg.num_players; p++) {
        uint32_t first = ls->acked_bundle[p];
        int count = (int)(ls->bundles - first);
        if (count > maxn) count = maxn;
        uint32_t end = first + (uint32_t)count, ack = ls->next_in[p];
        bool changed = !ls->sent_once[p] || first != ls->last_first[p] || end != ls->last_end[p] || ack != ls->last_ack[p];
        if (!changed && !(count > 0 && now_ms - ls->last_send_ms[p] >= resend)) continue;
        put_fixed(ls, buf, first, count, ack);
        for (int i = 0; i < count; i++)
            for (int q = 0; q < ls->cfg.num_players; q++)
                put_input(buf + PKT_FIXED + (i * ls->cfg.num_players + q) * LS_INPUT_BYTES, &ls->bundle[(first + (uint32_t)i) % LS_WINDOW][q]);
        send_msg(ls, p - 1, LS_CH_BUNDLE, buf, (size_t)(PKT_FIXED + count * per));
        ls->sent_once[p] = true; ls->last_first[p] = first; ls->last_end[p] = end; ls->last_ack[p] = ack; ls->last_send_ms[p] = now_ms;
    }
}

void lockstep_on_message(Lockstep* ls, int peer, uint8_t channel, const uint8_t* d, size_t n)
{
    if (ls->status == LS_FAILED) return;
    if (n < PKT_FIXED) { ls->stat_msgs_bad++; return; }
    uint32_t first = rd32(d), ack = rd32(d + 5), hf = rd32(d + 10), hv = rd32(d + 14);
    int count = d[4];
    if (d[9] > 1) { ls->stat_msgs_bad++; return; }
    bool hvalid = d[9] == 1;
    const uint8_t* body = d + PKT_FIXED;

    if (ls->cfg.is_host) {
        if (channel != LS_CH_INPUT || peer < 0 || peer >= ls->cfg.num_players - 1) { ls->stat_msgs_bad++; return; }
        int p = peer + 1;
        if (count > LS_WINDOW || n != (size_t)(PKT_FIXED + count * LS_INPUT_BYTES)) { ls->stat_msgs_bad++; return; }
        LsInput in[LS_WINDOW];
        for (int i = 0; i < count; i++) if (!get_input(body + i * LS_INPUT_BYTES, &in[i])) { ls->stat_msgs_bad++; return; }
        if (ack > ls->bundles) { ls->stat_msgs_bad++; return; }            /* acknowledges a bundle that does not exist */
        ls->stat_msgs_in++;
        if (ack > ls->acked_bundle[p]) ls->acked_bundle[p] = ack;
        for (int i = 0; i < count; i++) {
            uint32_t f = first + (uint32_t)i;
            if (f != ls->next_in[p]) continue;                              /* old (already have it) or a gap */
            if (f >= ls->bundles + LS_WINDOW) break;
            ls->inp[p][f % LS_WINDOW] = in[i];
            ls->next_in[p]++;
        }
        note_peer_hash(ls, p, hvalid, hf, hv);
        host_advance(ls);
        return;
    }
    if (channel != LS_CH_BUNDLE || peer != 0) { ls->stat_msgs_bad++; return; }
    int np = ls->cfg.num_players;
    if (count > LS_WINDOW || n != (size_t)(PKT_FIXED + count * np * LS_INPUT_BYTES)) { ls->stat_msgs_bad++; return; }
    LsInput in[LS_WINDOW][LS_MAX_PLAYERS];
    for (int i = 0; i < count; i++)
        for (int q = 0; q < np; q++)
            if (!get_input(body + (i * np + q) * LS_INPUT_BYTES, &in[i][q])) { ls->stat_msgs_bad++; return; }
    if (ack > ls->next_local) { ls->stat_msgs_bad++; return; }              /* acknowledges inputs we never sent */
    ls->stat_msgs_in++;
    if (ack > ls->acked_in) ls->acked_in = ack;
    for (int i = 0; i < count; i++) {
        uint32_t f = first + (uint32_t)i;
        if (f != ls->bundles) continue;
        for (int q = 0; q < np; q++) ls->bundle[f % LS_WINDOW][q] = in[i][q];
        ls->bundles++;
    }
    note_peer_hash(ls, 0, hvalid, hf, hv);
}

void lockstep_on_peer_disconnected(Lockstep* ls, int peer)
{
    (void)peer;
    fail(ls, LS_FAIL_DISCONNECTED, ls->frame, ls->cfg.is_host ? peer + 1 : 0);
}

/* ------------------------------------------------------------------ the installed session */
static Lockstep* g_installed;
static LsHooks   g_hooks;

void lockstep_install(Lockstep* ls, const LsHooks* hooks)
{
    g_installed = ls;
    if (hooks) g_hooks = *hooks; else memset(&g_hooks, 0, sizeof g_hooks);
}
void lockstep_uninstall(void) { g_installed = NULL; memset(&g_hooks, 0, sizeof g_hooks); }
Lockstep* lockstep_installed(const LsHooks** hooks_out)
{
    if (hooks_out) *hooks_out = &g_hooks;
    return g_installed;
}
bool lockstep_installed_input(int player, PlatInput* out, bool* in_game)
{
    if (!g_installed) return false;
    bool ig = lockstep_player_input(g_installed, player, out);
    if (in_game) *in_game = ig;
    return true;
}
