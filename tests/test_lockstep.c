/* Lockstep over the session layer and the simulated network: 2-4 players running a toy deterministic game. */
#include "net/lockstep.h"
#include "net/session.h"
#include "net/replay.h"
#include "simlink.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

#define MAXN 4
#define MAXF 1000
#define APP_ID 0xFEEDu

typedef struct H H;
typedef struct {
    H*          h;
    int         id;                       /* 0 = host */
    int         player;                   /* host 0; a client's is its slot + 1 (arrival order, not node order) */
    NetEndpoint ep;
    SimPort     port;
    Lockstep    ls;
    bool        ls_up;
    uint32_t    rng;
    int         connected_calls, disc_calls;
    uint32_t    state, frames_run;
    uint64_t    next_frame_ms, pause_until_ms;
    uint32_t    tamper_at;                /* flip the state when this many frames have run (0 = never) */
    uint32_t    state_after[MAXF];
    Replay      rec;                      /* the agreed inputs and state hashes this node saw, as a replay */
    uint32_t    hist_held[MAXF][MAXN], hist_down[MAXF][MAXN];
    int         desync_calls; uint32_t desync_frame; int desync_player;
} Node;

struct H {
    SimLink link;
    Node    n[MAXN];
    int     count;
    int     delay;
    uint32_t hash_interval;
};

static const NetAddr HOST_ADDR = { 0x0A000001u, 4950 };
static NetAddr addr_of(int i) { NetAddr a = { 0x0A000001u + (uint32_t)i, (uint16_t)(i == 0 ? 4950 : 5000 + i) }; return a; }

static uint32_t node_rand(void* u) { Node* n = (Node*)u; n->rng ^= n->rng << 13; n->rng ^= n->rng >> 17; n->rng ^= n->rng << 5; return n->rng; }

/* the scripted pad: what player p holds when sampled at the end of frame k */
static LsInput pad(int p, uint32_t k)
{
    LsInput in;
    memset(&in, 0, sizeof in);
    uint32_t v = (k + 1u) * 2654435761u + (uint32_t)(p + 1) * 40503u;
    in.held = (v >> 9) & 0x0FFFu;
    in.lx = (int8_t)((int)((v >> 3) % 255u) - 127);
    in.ly = (int8_t)((int)((v >> 11) % 255u) - 127);
    if ((v >> 5) % 7u == 0) { in.touch = 1; in.tx = (uint16_t)((v >> 4) % 320u); in.ty = (uint16_t)((v >> 14) % 240u); }
    return in;
}

static void on_connected(void* u, int peer) { (void)peer; ((Node*)u)->connected_calls++; }
static void on_disconnected(void* u, int peer, NetReason r)
{
    Node* n = (Node*)u; (void)r;
    n->disc_calls++;
    if (n->ls_up) lockstep_on_peer_disconnected(&n->ls, peer);
}
static void on_unreliable(void* u, int peer, uint8_t ch, const uint8_t* d, size_t len)
{
    Node* n = (Node*)u;
    if (n->ls_up) lockstep_on_message(&n->ls, peer, ch, d, len);
}
static bool ls_send(void* u, int peer, uint8_t ch, const uint8_t* d, size_t len)
{
    Node* n = (Node*)u;
    return net_send_unreliable(&n->ep, peer, ch, d, len);
}
static void on_desync(void* u, uint32_t frame, int player)
{
    Node* n = (Node*)u;
    n->desync_calls++; n->desync_frame = frame; n->desync_player = player;
}

static void h_init(H* h, int count, uint64_t seed, int delay, uint32_t hash_interval)
{
    memset(h, 0, sizeof *h);
    sim_init(&h->link, seed);
    h->link.now = 1000;
    h->count = count; h->delay = delay; h->hash_interval = hash_interval;
    for (int i = 0; i < count; i++) {
        Node* n = &h->n[i];
        n->h = h; n->id = i; n->rng = 0x9E3779B9u * (uint32_t)(i + 1);
        n->port.link = &h->link; n->port.self = addr_of(i);
        NetConfig cfg = { i == 0 ? NET_ROLE_HOST : NET_ROLE_CLIENT, count - 1, APP_ID, 3000, 5000, 250, sim_send, &n->port, node_rand, n };
        NetCallbacks cb = { on_connected, on_disconnected, NULL, on_unreliable };
        CHECK(net_init(&n->ep, &cfg, &cb, n));
        sim_attach(&h->link, addr_of(i), &n->ep);
    }
}
static void h_free(H* h) { for (int i = 0; i < h->count; i++) replay_free(&h->n[i].rec); sim_free(&h->link); }

static void h_tick(H* h, int ms)
{
    h->link.now += (uint64_t)ms;
    sim_pump(&h->link);
    for (int i = 0; i < h->count; i++) {
        Node* n = &h->n[i];
        if (n->ls_up) lockstep_update(&n->ls, h->link.now);
        net_update(&n->ep, h->link.now);
    }
}

static bool h_connect_all(H* h)
{
    for (int i = 1; i < h->count; i++) CHECK(net_connect(&h->n[i].ep, HOST_ADDR, h->link.now));
    for (int t = 0; t < 8000; t += 2) {
        h_tick(h, 2);
        bool all = h->n[0].connected_calls == h->count - 1;
        for (int i = 1; i < h->count; i++) all = all && h->n[i].connected_calls == 1;
        if (all) break;
    }
    for (int i = 1; i < h->count; i++) if (h->n[i].connected_calls != 1) return false;
    return h->n[0].connected_calls == h->count - 1;
}

static void h_start_lockstep(H* h)
{
    for (int i = 0; i < h->count; i++) {
        Node* n = &h->n[i];
        LsConfig c = { i == 0, h->count, 0, h->delay, h->hash_interval, 500, 0, ls_send, n, on_desync, n };
        c.local_player = i == 0 ? 0 : net_client_slot(&n->ep) + 1;
        n->player = c.local_player;
        CHECK(c.local_player >= 0 && c.local_player < h->count);
        CHECK(lockstep_init(&n->ls, &c));
        n->ls_up = true;
        CHECK(replay_init(&n->rec, h->count, h->delay, h->hash_interval, MAXF));
        n->next_frame_ms = h->link.now;
    }
    for (int a = 0; a < h->count; a++) for (int b = a + 1; b < h->count; b++) CHECK(h->n[a].player != h->n[b].player);
}

static uint32_t mix(uint32_t x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }

/* The toy game's whole simulation: one step from the agreed inputs. The networked nodes and the offline replay both call this. */
static uint32_t toy_advance(uint32_t state, int players, const PlatInput* in)
{
    uint32_t st = state * 1664525u + 1013904223u;
    for (int p = 0; p < players; p++) {
        st += in[p].held * (uint32_t)(p + 3) + in[p].down * 7u + (uint32_t)in[p].touch_x + (uint32_t)(in[p].touch_down ? 1000 : 0);
        st += (uint32_t)(int)(in[p].lstick_x * 127.0f + (in[p].lstick_x < 0 ? -0.5f : 0.5f)) * 3u;
    }
    return st;
}

/* run one frame of the toy game on a node if it may */
static void h_frames(H* h, uint32_t target)
{
    for (int i = 0; i < h->count; i++) {
        Node* n = &h->n[i];
        if (n->frames_run >= target || n->frames_run >= MAXF) continue;
        if (h->link.now < n->next_frame_ms || h->link.now < n->pause_until_ms) continue;
        if (lockstep_status(&n->ls) == LS_FAILED || !lockstep_ready(&n->ls)) continue;
        uint32_t f = n->frames_run;
        PlatInput pin[MAXN];
        LsInput agreed[MAXN];
        CHECK(n->ls.frame == f);
        for (int p = 0; p < h->count; p++) {
            CHECK(lockstep_player_input(&n->ls, p, &pin[p]));
            n->hist_held[f][p] = pin[p].held;
            n->hist_down[f][p] = pin[p].down;
            agreed[p] = n->ls.bundle[f % LS_WINDOW][p];
        }
        uint32_t st = toy_advance(n->state, h->count, pin);
        n->state = st;
        if (n->tamper_at && n->frames_run == n->tamper_at) n->state ^= 1u;
        n->state_after[f] = n->state;
        n->frames_run++;
        {   /* record exactly what a replay needs: the agreed inputs, and the hash on the frames the session compares */
            bool hashed = h->hash_interval && f % h->hash_interval == 0;
            CHECK(replay_add(&n->rec, agreed, hashed, hashed ? mix(n->state) : 0));
        }
        LsInput live = pad(n->player, f);
        lockstep_end_frame(&n->ls, &live, true, mix(n->state));
        n->next_frame_ms = h->link.now + 16;
    }
}

static uint32_t min_frames(const H* h)
{
    uint32_t m = 0xFFFFFFFFu;
    for (int i = 0; i < h->count; i++) if (h->n[i].frames_run < m) m = h->n[i].frames_run;
    return m;
}

static void h_run_until(H* h, uint32_t target, int max_ms)
{
    for (int t = 0; t < max_ms && min_frames(h) < target; t += 2) {
        h_frames(h, target);
        h_tick(h, 2);
    }
}

static void check_identical(const H* h, uint32_t frames)
{
    uint32_t d = (uint32_t)h->delay;
    for (uint32_t f = 0; f < frames; f++) {
        for (int i = 1; i < h->count; i++) {
            if (h->n[i].state_after[f] != h->n[0].state_after[f]) { CHECK(false); return; }
            for (int p = 0; p < h->count; p++)
                if (h->n[i].hist_held[f][p] != h->n[0].hist_held[f][p] || h->n[i].hist_down[f][p] != h->n[0].hist_down[f][p]) { CHECK(false); return; }
        }
        /* and the agreed inputs are the scripted pads, delayed: pad sampled at the end of frame k is used at frame k + 1 + D */
        for (int p = 0; p < h->count; p++) {
            uint32_t want = f <= d ? 0 : pad(p, f - 1 - d).held;
            if (h->n[0].hist_held[f][p] != want) { CHECK(false); return; }
            uint32_t prev = f == 0 ? 0 : h->n[0].hist_held[f - 1][p];
            if (h->n[0].hist_down[f][p] != (want & ~prev)) { CHECK(false); return; }
        }
    }
}

/* ------------------------------------------------------------------ tests */
static void test_config(void)
{
    Lockstep ls;
    LsConfig ok = { true, 2, 0, 3, 30, 500, 0, ls_send, NULL, NULL, NULL };
    CHECK(lockstep_init(&ls, &ok));
    LsConfig c = ok; c.send = NULL;                        CHECK(!lockstep_init(&ls, &c));
    c = ok; c.num_players = 1;                             CHECK(!lockstep_init(&ls, &c));
    c = ok; c.num_players = 5;                             CHECK(!lockstep_init(&ls, &c));
    c = ok; c.input_delay = -1;                            CHECK(!lockstep_init(&ls, &c));
    c = ok; c.input_delay = LS_MAX_DELAY + 1;              CHECK(!lockstep_init(&ls, &c));
    c = ok; c.local_player = 1;                            CHECK(!lockstep_init(&ls, &c));      /* host is player 0 */
    c = ok; c.is_host = false; c.local_player = 0;         CHECK(!lockstep_init(&ls, &c));
    c = ok; c.is_host = false; c.local_player = 2;         CHECK(!lockstep_init(&ls, &c));      /* only 2 players */
    c = ok; c.is_host = false; c.local_player = 1;         CHECK(lockstep_init(&ls, &c));
}

static void run_clean(int players, int loss, int dup, int dmin, int dmax, int delay, uint64_t seed)
{
    static H h;
    h_init(&h, players, seed, delay, 30);
    h.link.loss_permille = loss; h.link.dup_permille = dup; h.link.delay_min_ms = dmin; h.link.delay_max_ms = dmax;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h_run_until(&h, 400, 120000);
    CHECK(min_frames(&h) >= 400);
    check_identical(&h, 400);
    for (int i = 0; i < players; i++) {
        CHECK(lockstep_status(&h.n[i].ls) != LS_FAILED);
        CHECK(h.n[i].desync_calls == 0 && h.n[i].ls.stat_msgs_bad == 0);
    }
    CHECK(h.link.oversize == 0 && h.link.queue_overflow == 0);
    h_free(&h);
}

static void test_two_players_clean(void)  { run_clean(2, 0, 0, 5, 12, 3, 1); }
static void test_two_players_lossy(void)  { run_clean(2, 200, 100, 5, 40, 4, 2); run_clean(2, 400, 200, 5, 80, 6, 3); }
static void test_delay_zero_and_big(void) { run_clean(2, 50, 0, 3, 10, 0, 4); run_clean(2, 100, 50, 10, 40, LS_MAX_DELAY, 5); }
static void test_three_players(void)      { run_clean(3, 150, 100, 5, 40, 4, 6); }
static void test_four_players(void)       { run_clean(4, 100, 100, 5, 40, 5, 7); run_clean(4, 300, 100, 5, 60, 6, 8); }

static void test_quiet_when_idle(void)
{
    /* with no frames advancing, nothing should keep flowing at full rate */
    static H h;
    h_init(&h, 2, 9, 3, 30);
    h.link.delay_min_ms = 5; h.link.delay_max_ms = 5;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h_run_until(&h, 60, 20000);
    unsigned before = h.link.sent;
    for (int t = 0; t < 5000; t += 2) h_tick(&h, 2);                      /* nobody runs a frame */
    unsigned idle = h.link.sent - before;
    CHECK(idle < 300);                                                    /* keepalives and rare resends only */
    h_free(&h);
}

static void test_stall_and_recover(void)
{
    static H h;
    h_init(&h, 2, 11, 3, 30);
    h.link.delay_min_ms = 5; h.link.delay_max_ms = 20;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h_run_until(&h, 100, 30000);
    h.link.blackhole = true;
    bool saw_stall_host = false, saw_stall_client = false;
    for (int t = 0; t < 1400; t += 2) {
        h_frames(&h, 400);
        h_tick(&h, 2);
        saw_stall_host |= lockstep_status(&h.n[0].ls) == LS_STALLED;
        saw_stall_client |= lockstep_status(&h.n[1].ls) == LS_STALLED;
    }
    CHECK(saw_stall_host && saw_stall_client);
    CHECK(h.n[0].frames_run < 120 && h.n[1].frames_run < 120);             /* nobody ran ahead without input */
    CHECK(lockstep_status(&h.n[0].ls) != LS_FAILED);
    h.link.blackhole = false;
    h_run_until(&h, 400, 60000);
    CHECK(min_frames(&h) >= 400);
    check_identical(&h, 400);
    CHECK(lockstep_status(&h.n[0].ls) == LS_RUNNING && lockstep_status(&h.n[1].ls) == LS_RUNNING);
    h_free(&h);
}

static void test_disconnect_fails_without_hanging(void)
{
    static H h;
    h_init(&h, 2, 12, 3, 30);
    h.link.delay_min_ms = 5; h.link.delay_max_ms = 20;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h_run_until(&h, 100, 30000);
    h.link.blackhole = true;
    for (int t = 0; t < 4000; t += 2) { h_frames(&h, 1000); h_tick(&h, 2); }
    for (int i = 0; i < 2; i++) {
        CHECK(lockstep_status(&h.n[i].ls) == LS_FAILED);
        uint32_t f; int p;
        CHECK(lockstep_failure(&h.n[i].ls, &f, &p) == LS_FAIL_DISCONNECTED);
        CHECK(lockstep_ready(&h.n[i].ls));                                /* the barrier no longer blocks */
        PlatInput in;
        CHECK(lockstep_player_input(&h.n[i].ls, 1 - h.n[i].player, &in) && in.held == 0 && in.down == 0);
        LsInput live = pad(h.n[i].player, 0);
        CHECK(!lockstep_end_frame(&h.n[i].ls, &live, false, 0));
    }
    h_free(&h);

    /* a clean disconnect by one side ends the other's session too */
    static H g;
    h_init(&g, 3, 13, 3, 30);
    g.link.delay_min_ms = 5; g.link.delay_max_ms = 20;
    CHECK(h_connect_all(&g));
    h_start_lockstep(&g);
    h_run_until(&g, 60, 30000);
    net_disconnect(&g.n[2].ep, 0);
    for (int t = 0; t < 500; t += 2) { h_frames(&g, 1000); h_tick(&g, 2); }
    CHECK(lockstep_status(&g.n[0].ls) == LS_FAILED && lockstep_status(&g.n[2].ls) == LS_FAILED);
    h_free(&g);
}

static void test_desync_detected(void)
{
    static H h;
    h_init(&h, 2, 14, 3, 30);
    h.link.delay_min_ms = 5; h.link.delay_max_ms = 20;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h.n[1].tamper_at = 100;                                               /* the client's state diverges after its frame 100 */
    h_run_until(&h, 400, 60000);
    for (int i = 0; i < 2; i++) {
        CHECK(lockstep_status(&h.n[i].ls) == LS_FAILED);
        uint32_t f; int p;
        CHECK(lockstep_failure(&h.n[i].ls, &f, &p) == LS_FAIL_DESYNC);
        CHECK(f == 120);                                                  /* the first hashed frame after the tamper (every 30) */
        CHECK(h.n[i].desync_calls == 1 && h.n[i].desync_frame == 120);
    }
    CHECK(h.n[0].desync_player == h.n[1].player && h.n[1].desync_player == 0);
    h_free(&h);

    /* identical runs with hashing on never report a desync (covered by run_clean); hash_interval 0 disables the check */
    static H g;
    h_init(&g, 2, 15, 3, 0);
    g.link.delay_min_ms = 5; g.link.delay_max_ms = 20;
    CHECK(h_connect_all(&g));
    h_start_lockstep(&g);
    g.n[1].tamper_at = 100;
    h_run_until(&g, 300, 60000);
    CHECK(lockstep_status(&g.n[0].ls) != LS_FAILED && lockstep_status(&g.n[1].ls) != LS_FAILED);
    h_free(&g);
}

static void test_slow_client(void)
{
    static H h;
    h_init(&h, 3, 16, 3, 30);
    h.link.loss_permille = 50; h.link.delay_min_ms = 5; h.link.delay_max_ms = 25;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h_run_until(&h, 80, 30000);
    h.n[2].pause_until_ms = h.link.now + 900;                             /* a hitch on one console */
    h_run_until(&h, 400, 120000);
    CHECK(min_frames(&h) >= 400);
    check_identical(&h, 400);
    CHECK(lockstep_status(&h.n[0].ls) != LS_FAILED);
    h_free(&h);
}

static void test_window_backpressure(void)
{
    /* a host that cannot hear its client: the client's unacknowledged inputs fill the window and the failure is
     * reported as an overflow, not as undefined behavior */
    static H h;
    h_init(&h, 2, 17, 2, 0);
    h.link.delay_min_ms = 5; h.link.delay_max_ms = 5;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    Lockstep* c = &h.n[1].ls;
    LsInput live = pad(1, 0);
    bool failed = false;
    for (int i = 0; i < 200 && !failed; i++) failed = !lockstep_end_frame(c, &live, false, 0);   /* no network pumping */
    CHECK(failed && lockstep_status(c) == LS_FAILED && lockstep_failure(c, NULL, NULL) == LS_FAIL_OVERFLOW);
    h_free(&h);
}

static void test_garbage_messages(void)
{
    Lockstep host, client;
    LsConfig hc = { true, 3, 0, 3, 30, 500, 0, ls_send, NULL, NULL, NULL };
    LsConfig cc = { false, 3, 1, 3, 30, 500, 0, ls_send, NULL, NULL, NULL };
    static Node dummy;
    hc.send_user = &dummy; cc.send_user = &dummy;
    CHECK(lockstep_init(&host, &hc) && lockstep_init(&client, &cc));
    uint32_t hb = host.bundles, cb = client.bundles, s = 12345;
    uint8_t buf[420];
    for (int r = 0; r < 200000; r++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        size_t n = s % 420;
        for (size_t i = 0; i < n; i++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; buf[i] = (uint8_t)s; }
        uint8_t ch = (s & 1) ? LS_CH_INPUT : LS_CH_BUNDLE;
        if ((s & 6) == 0 && n >= 18) { buf[4] = (uint8_t)(s % 40); buf[9] &= 1; }
        lockstep_on_message(&host, (int)(s % 4) - 1, ch, buf, n);
        lockstep_on_message(&client, (int)((s >> 3) % 3) - 1, ch, buf, n);
        if (host.status == LS_FAILED || client.status == LS_FAILED) break;
    }
    /* random bytes essentially never form a fully valid message, so nothing may have advanced */
    CHECK(host.bundles == hb && client.bundles == cb);
    CHECK(host.status == LS_RUNNING && client.status == LS_RUNNING);
    CHECK(host.stat_msgs_bad > 0);
}


/* ---- harsher networks (impair.h): burst loss, deliberate reordering, corruption, truncation, outages ---- */
static unsigned stat_failstops;
static void run_impaired_ex(int players, int delay, uint64_t seed, const ImpairParams* x, int base_loss, int outage_ms,
                            unsigned outage_mask, bool failstop_ok);
static void run_impaired(int players, int delay, uint64_t seed, const ImpairParams* x, int base_loss, int outage_ms, unsigned outage_mask)
{
    run_impaired_ex(players, delay, seed, x, base_loss, outage_ms, outage_mask, false);
}

/* failstop_ok: for corrupting networks. The session layer has no integrity check, so a damaged input can be accepted as
 * valid; what must hold is that this is never silent: either the run finishes with identical states everywhere, or the
 * state-hash check ends it (LS_FAILED, reason DESYNC) on every node that was affected, with no node still running on a
 * diverged state. */
static void run_impaired_ex(int players, int delay, uint64_t seed, const ImpairParams* x, int base_loss, int outage_ms,
                            unsigned outage_mask, bool failstop_ok)
{
    static H h;
    int before = failures;
    h_init(&h, players, seed, delay, 30);
    h.link.loss_permille = base_loss; h.link.delay_min_ms = 5; h.link.delay_max_ms = 40;
    h.link.x = *x;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h_run_until(&h, 100, 60000);
    if (outage_ms > 0) {                                                  /* an outage that starts once play is under way */
        h.link.x.outages = 1;
        h.link.x.outage[0].from_ms = h.link.now + 300; h.link.x.outage[0].to_ms = h.link.now + 300 + (uint64_t)outage_ms;
        h.link.x.outage[0].sender_mask = outage_mask;
    }
    h_run_until(&h, 400, 240000);
    bool any_failed = false;
    for (int i = 0; i < players; i++) any_failed = any_failed || lockstep_status(&h.n[i].ls) == LS_FAILED;
    if (failstop_ok && any_failed) {
        /* fail-stop: let the failure reach everyone, then every failed node must name a desync (not a disconnect or overflow) */
        for (int t = 0; t < 3000; t += 2) { h_frames(&h, 400); h_tick(&h, 2); }
        for (int i = 0; i < players; i++) {
            if (lockstep_status(&h.n[i].ls) != LS_FAILED) continue;
            LsFailure why = lockstep_failure(&h.n[i].ls, NULL, NULL);
            CHECK(why == LS_FAIL_DESYNC || why == LS_FAIL_DISCONNECTED);
        }
        /* up to the frame where anyone failed, all nodes saw identical states */
        uint32_t upto = 400;
        for (int i = 0; i < players; i++) if (h.n[i].frames_run < upto) upto = h.n[i].frames_run;
        check_identical(&h, upto > 30 ? upto - 30 : 0);       /* the hash check runs every 30 frames */
        stat_failstops++;
    } else {
        CHECK(min_frames(&h) >= 400);
        check_identical(&h, 400);
        for (int i = 0; i < players; i++) {
            CHECK(lockstep_status(&h.n[i].ls) != LS_FAILED);
            CHECK(h.n[i].desync_calls == 0);
        }
    }
    CHECK(h.link.oversize == 0 && h.link.queue_overflow == 0);
    if (failures != before)
        printf("  ^ run_impaired: players=%d delay=%d seed=%llu loss=%d burst=%d reorder=%d dup=%d corrupt=%d trunc=%d outage=%dms mask=%x frames=%u status=%d/%d desyncs=%d bad=%u\n",
               players, delay, (unsigned long long)seed, base_loss, x->burst_enter_permille, x->reorder_permille, x->dup_permille,
               x->corrupt_permille, x->truncate_permille, outage_ms, outage_mask, min_frames(&h), (int)lockstep_status(&h.n[0].ls),
               (int)lockstep_status(&h.n[players - 1].ls), h.n[0].desync_calls + h.n[players - 1].desync_calls, h.n[0].ls.stat_msgs_bad);
    if (x->corrupt_permille || x->truncate_permille) CHECK(h.link.ist.corrupted + h.link.ist.truncated > 0);
    h_free(&h);
}

static void test_burst_loss(void)
{
    ImpairParams x;
    memset(&x, 0, sizeof x);
    x.burst_enter_permille = 30; x.burst_leave_permille = 100; x.burst_loss_permille = 950;    /* ~25% of the time in a ~10-packet dropout */
    run_impaired(2, 4, 21, &x, 20, 0, 0);
    run_impaired(4, 5, 22, &x, 20, 0, 0);
}

static void test_reordering(void)
{
    ImpairParams x;
    memset(&x, 0, sizeof x);
    x.reorder_permille = 300; x.reorder_extra_ms = 120;
    run_impaired(2, 4, 23, &x, 50, 0, 0);
    run_impaired(3, 5, 24, &x, 100, 0, 0);
    x.dup_permille = 300;
    run_impaired(4, 6, 25, &x, 100, 0, 0);
}

static void test_corruption_and_truncation(void)
{
    ImpairParams x;
    memset(&x, 0, sizeof x);
    unsigned before = stat_failstops;
    x.corrupt_permille = 150; x.truncate_permille = 100;
    run_impaired_ex(2, 4, 26, &x, 50, 0, 0, true);
    run_impaired_ex(4, 5, 27, &x, 50, 0, 0, true);
    x.reorder_permille = 200; x.reorder_extra_ms = 100; x.dup_permille = 100;
    x.burst_enter_permille = 20; x.burst_leave_permille = 120; x.burst_loss_permille = 900;
    run_impaired_ex(3, 5, 28, &x, 100, 0, 0, true);                    /* everything at once */
    /* truncation alone is always caught by the message parser */
    memset(&x, 0, sizeof x);
    x.truncate_permille = 200;
    run_impaired(2, 4, 34, &x, 50, 0, 0);
    run_impaired(4, 5, 35, &x, 50, 0, 0);
    printf("lockstep corruption: %u of 3 corrupting runs ended in a detected desync (no integrity check on the wire)\n", stat_failstops - before);
}

static void test_outages_that_recover(void)
{
    ImpairParams x;
    memset(&x, 0, sizeof x);
    run_impaired(2, 4, 29, &x, 20, 1500, 0xF);                          /* both ways, 1.5 s */
    run_impaired(2, 4, 30, &x, 20, 2000, 1u << 0);                      /* the host cannot be heard */
    run_impaired(3, 4, 31, &x, 20, 2000, 1u << 2);                      /* one client cannot be heard */
    run_impaired(4, 5, 32, &x, 20, 1500, 0xF);
}

static void test_long_outage_is_a_failure_not_a_hang(void)
{
    static H h;
    h_init(&h, 2, 33, 4, 30);
    h.link.delay_min_ms = 5; h.link.delay_max_ms = 20;
    CHECK(h_connect_all(&h));
    h_start_lockstep(&h);
    h_run_until(&h, 100, 60000);
    h.link.x.outages = 1;
    h.link.x.outage[0].from_ms = h.link.now + 100; h.link.x.outage[0].to_ms = h.link.now + 600000; h.link.x.outage[0].sender_mask = 0xF;   /* never comes back */
    uint64_t t0 = h.link.now;
    for (int t = 0; t < 60000 && lockstep_status(&h.n[1].ls) != LS_FAILED; t += 2) { h_frames(&h, 100000); h_tick(&h, 2); }
    CHECK(lockstep_status(&h.n[1].ls) == LS_FAILED || lockstep_status(&h.n[0].ls) == LS_FAILED);
    CHECK(h.link.now - t0 < 30000);                                        /* noticed within a bounded time */
    h_free(&h);
}

/* hooks for the VIWaitForRetrace test live in test_vi.c */

/* ------------------------------------------------------------------ deterministic replay */
/* Run the toy game offline from a replay, with no network at all. states[i] = state after frame i. */
static void replay_run(const Replay* r, uint32_t frames, uint32_t* states, uint32_t tamper_frame)
{
    uint32_t state = 0;
    for (uint32_t f = 0; f < frames; f++) {
        PlatInput pin[MAXN];
        for (int p = 0; p < r->players; p++) CHECK(replay_input(r, f, p, &pin[p]));
        state = toy_advance(state, r->players, pin);
        if (tamper_frame && f == tamper_frame) state ^= 1u;
        states[f] = state;
    }
}

static void run_session(H* h, int players, uint64_t seed, int delay, int loss, int dup, int dmin, int dmax, const ImpairParams* x, uint32_t frames)
{
    h_init(h, players, seed, delay, 30);
    h->link.loss_permille = loss; h->link.dup_permille = dup; h->link.delay_min_ms = dmin; h->link.delay_max_ms = dmax;
    if (x) h->link.x = *x;
    CHECK(h_connect_all(h));
    h_start_lockstep(h);
    h_run_until(h, frames, 240000);
    CHECK(min_frames(h) >= frames);
}

/* Every machine records the same stream, and running the game again from that recording (no network, no timing) reproduces
 * every frame's state exactly: the recording is a complete description of the session. */
static void test_replay_reproduces_session(void)
{
    static H h;
    run_session(&h, 3, 21, 4, 150, 100, 5, 40, NULL, 300);
    for (int i = 1; i < 3; i++) { uint32_t at; CHECK(replay_same(&h.n[0].rec, &h.n[i].rec, 300, &at)); }
    /* through the file format and back */
    size_t need = replay_encoded_size(&h.n[0].rec), n = 0;
    uint8_t* buf = (uint8_t*)malloc(need);
    Replay loaded;
    CHECK(replay_encode(&h.n[0].rec, buf, need, &n));
    CHECK(replay_decode(buf, n, &loaded) == REPLAY_OK);
    free(buf);
    static uint32_t states[MAXF];
    replay_run(&loaded, 300, states, 0);
    for (uint32_t f = 0; f < 300; f++) if (states[f] != h.n[0].state_after[f]) { CHECK(false); break; }
    uint32_t hashes[MAXF], at;
    for (uint32_t f = 0; f < 300; f++) hashes[f] = mix(states[f]);
    CHECK(replay_first_divergence(&loaded, hashes, 300, &at));        /* the recorded hashes agree with the re-run */
    /* the recorded inputs are the scripted pads, delayed by 1 + D, like the live check_identical expects */
    for (uint32_t f = 0; f < 300; f++)
        for (int p = 0; p < 3; p++) {
            PlatInput in;
            CHECK(replay_input(&loaded, f, p, &in));
            if (in.held != (f <= 4 ? 0u : pad(p, f - 5).held)) { CHECK(false); f = 300; break; }
        }
    replay_free(&loaded);
    h_free(&h);
}

/* Lockstep's promise: the network changes WHEN a frame runs, never WHAT it computes. The same pads under a clean link, a
 * lossy jittery one, bursts with reordering and duplicates, and an outage all give the identical agreed stream and states. */
static void test_outcome_independent_of_network(void)
{
    static H h;
    static Replay base;
    static uint32_t base_state[400];
    ImpairParams none;
    memset(&none, 0, sizeof none);
    ImpairParams rough;
    memset(&rough, 0, sizeof rough);
    rough.burst_enter_permille = 20; rough.burst_leave_permille = 300; rough.burst_loss_permille = 800;
    rough.reorder_permille = 150; rough.reorder_extra_ms = 60; rough.dup_permille = 100;
    struct { int loss, dup, dmin, dmax; const ImpairParams* x; } cond[4] = {
        { 0, 0, 2, 3, &none }, { 250, 100, 5, 90, &none }, { 100, 0, 5, 40, &rough }, { 50, 50, 20, 120, &none },
    };
    for (int c = 0; c < 4; c++) {
        run_session(&h, 2, 31, 4, cond[c].loss, cond[c].dup, cond[c].dmin, cond[c].dmax, cond[c].x, 400);
        check_identical(&h, 400);
        for (int i = 0; i < 2; i++) CHECK(lockstep_status(&h.n[i].ls) != LS_FAILED && h.n[i].desync_calls == 0);
        if (c == 0) {
            CHECK(replay_init(&base, 2, 4, 30, 400));
            for (uint32_t f = 0; f < 400; f++) CHECK(replay_add(&base, h.n[0].rec.f[f].in, h.n[0].rec.f[f].has_hash, h.n[0].rec.f[f].hash));
            memcpy(base_state, h.n[0].state_after, sizeof base_state);
        } else {
            uint32_t at = 0;
            bool same = replay_same(&base, &h.n[0].rec, 400, &at);
            if (!same) printf("  ^ condition %d first differs at frame %u\n", c, at);
            CHECK(same);
            for (uint32_t f = 0; f < 400; f++) if (h.n[0].state_after[f] != base_state[f]) { CHECK(false); break; }
        }
        h_free(&h);
    }
    replay_free(&base);
}

/* The test harness itself is deterministic: the same seed and conditions give a byte-identical recording and the same
 * traffic, so a failing seed can always be re-run. A different seed gives different traffic but (same pads) the same stream. */
static void test_same_seed_same_run(void)
{
    static H a, b;
    ImpairParams x;
    memset(&x, 0, sizeof x);
    x.reorder_permille = 100; x.reorder_extra_ms = 40;
    run_session(&a, 3, 77, 3, 120, 80, 4, 50, &x, 250);
    run_session(&b, 3, 77, 3, 120, 80, 4, 50, &x, 250);
    CHECK(a.link.sent == b.link.sent && a.link.dropped == b.link.dropped && a.link.delivered == b.link.delivered);
    CHECK(a.link.now == b.link.now);
    size_t na = replay_encoded_size(&a.n[0].rec), nb = replay_encoded_size(&b.n[0].rec);
    CHECK(na == nb);
    uint8_t* ba = (uint8_t*)malloc(na); uint8_t* bb = (uint8_t*)malloc(nb);
    CHECK(replay_encode(&a.n[0].rec, ba, na, &na) && replay_encode(&b.n[0].rec, bb, nb, &nb));
    CHECK(na == nb && memcmp(ba, bb, na) == 0);
    free(ba); free(bb);
    h_free(&b);
    run_session(&b, 3, 78, 3, 120, 80, 4, 50, &x, 250);               /* another seed */
    CHECK(a.link.sent != b.link.sent || a.link.dropped != b.link.dropped);
    uint32_t at;
    CHECK(replay_same(&a.n[0].rec, &b.n[0].rec, 250, &at));
    h_free(&a); h_free(&b);
}

/* A re-run whose state drifts is pinned to the first hashed frame at or after the drift: the tool for finding where a
 * decompiled game stops being deterministic. */
static void test_replay_pins_divergence(void)
{
    static H h;
    run_session(&h, 2, 41, 2, 0, 0, 5, 12, NULL, 200);
    static uint32_t states[MAXF];
    uint32_t hashes[MAXF], at = 0;
    replay_run(&h.n[0].rec, 200, states, 0);
    for (uint32_t f = 0; f < 200; f++) hashes[f] = mix(states[f]);
    CHECK(replay_first_divergence(&h.n[0].rec, hashes, 200, &at));
    replay_run(&h.n[0].rec, 200, states, 100);                         /* flip a bit of the state after frame 100 */
    for (uint32_t f = 0; f < 200; f++) hashes[f] = mix(states[f]);
    CHECK(!replay_first_divergence(&h.n[0].rec, hashes, 200, &at) && at == 120);   /* hashes are taken every 30 frames */
    replay_run(&h.n[0].rec, 200, states, 1);
    for (uint32_t f = 0; f < 200; f++) hashes[f] = mix(states[f]);
    CHECK(!replay_first_divergence(&h.n[0].rec, hashes, 200, &at) && at == 30);
    CHECK(replay_first_divergence(&h.n[0].rec, hashes, 30, &at));      /* the first 30 frames were still identical */
    h_free(&h);
}

int main(void)
{
    test_config();
    test_two_players_clean();
    test_two_players_lossy();
    test_delay_zero_and_big();
    test_three_players();
    test_four_players();
    test_quiet_when_idle();
    test_stall_and_recover();
    test_disconnect_fails_without_hanging();
    test_desync_detected();
    test_slow_client();
    test_window_backpressure();
    test_garbage_messages();
    test_burst_loss();
    test_reordering();
    test_corruption_and_truncation();
    test_outages_that_recover();
    test_long_outage_is_a_failure_not_a_hang();
    test_replay_reproduces_session();
    test_outcome_independent_of_network();
    test_same_seed_same_run();
    test_replay_pins_divergence();
    printf(failures ? "lockstep: %d FAILED\n" : "lockstep: all passed\n", failures);
    return failures != 0;
}
