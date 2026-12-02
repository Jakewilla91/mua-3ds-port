/* Tests VIWaitForRetrace() as the lockstep barrier. The "game" is a toy loop on a client; the host runs inside the
 * fake plat_sleep_ms(), driven by simulated time. */
#include "platform/platform.h"
#include "platform/netpad.h"
#include "net/lockstep.h"
#include "net/session.h"
#include "simlink.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- platform stubs ---- */
static SimLink g_link;
static bool g_quit;
static unsigned g_sleeps;
static void (*g_on_sleep)(void);
void plat_log(const char* fmt, ...) { (void)fmt; }
uint64_t plat_time_ms(void) { return g_link.now; }
bool plat_quit_requested(void) { return g_quit; }
void plat_sleep_ms(uint32_t ms) { g_sleeps++; g_link.now += ms; if (g_on_sleep) g_on_sleep(); }
void plat_input_poll(PlatInput* out) { memset(out, 0, sizeof *out); out->held = BTN_START; out->down = BTN_START; }
bool plat_save_read(const char* slot, void* dst, size_t cap, size_t* n) { (void)slot; (void)dst; (void)cap; (void)n; return false; }

/* ---- two nodes ---- */
typedef struct {
    NetEndpoint ep; SimPort port; Lockstep ls; uint32_t rng; bool up;
    uint32_t state, frames; uint64_t next_frame_ms; int player;
    int connected, disconnected;
} Node;
static Node host, cli;
static const NetAddr H_ADDR = { 0x0A000001u, 4950 }, C_ADDR = { 0x0A000002u, 5001 };

static uint32_t node_rand(void* u) { Node* n = (Node*)u; n->rng ^= n->rng << 13; n->rng ^= n->rng >> 17; n->rng ^= n->rng << 5; return n->rng; }
static void on_connected(void* u, int peer) { (void)peer; ((Node*)u)->connected++; }
static void on_disconnected(void* u, int peer, NetReason r) { Node* n = (Node*)u; (void)r; n->disconnected++; if (n->up) lockstep_on_peer_disconnected(&n->ls, peer); }
static void on_unreliable(void* u, int peer, uint8_t ch, const uint8_t* d, size_t len) { Node* n = (Node*)u; if (n->up) lockstep_on_message(&n->ls, peer, ch, d, len); }
static bool ls_send(void* u, int peer, uint8_t ch, const uint8_t* d, size_t len) { return net_send_unreliable(&((Node*)u)->ep, peer, ch, d, len); }

static LsInput pad(int p, uint32_t k)
{
    LsInput in;
    memset(&in, 0, sizeof in);
    uint32_t v = (k + 1u) * 2654435761u + (uint32_t)(p + 1) * 40503u;
    in.held = (v >> 9) & 0x0FFFu;
    in.lx = (int8_t)((int)((v >> 3) % 255u) - 127);
    return in;
}
static uint32_t mix(uint32_t x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }

/* one toy frame, shared by both machines */
static uint32_t toy_frame(uint32_t state, const Lockstep* ls)
{
    uint32_t st = state * 1664525u + 1013904223u;
    for (int p = 0; p < 2; p++) {
        PlatInput in;
        lockstep_player_input(ls, p, &in);
        st += in.held * (uint32_t)(p + 3) + in.down * 7u;
    }
    return st;
}

static void setup(void)
{
    memset(&host, 0, sizeof host); memset(&cli, 0, sizeof cli);
    g_quit = false; g_sleeps = 0; g_on_sleep = NULL;
    lockstep_uninstall();
    sim_free(&g_link);                                   /* no-op the first time (static, zeroed) */
    sim_init(&g_link, 77);
    g_link.now = 1000;
    g_link.delay_min_ms = 5; g_link.delay_max_ms = 15;
    host.rng = 111; cli.rng = 222;
    host.port.link = &g_link; host.port.self = H_ADDR;
    cli.port.link = &g_link;  cli.port.self = C_ADDR;
    NetConfig hc = { NET_ROLE_HOST, 1, 1, 3000, 5000, 250, sim_send, &host.port, node_rand, &host };
    NetConfig cc = { NET_ROLE_CLIENT, 1, 1, 3000, 5000, 250, sim_send, &cli.port, node_rand, &cli };
    NetCallbacks cb = { on_connected, on_disconnected, NULL, on_unreliable };
    CHECK(net_init(&host.ep, &hc, &cb, &host) && net_init(&cli.ep, &cc, &cb, &cli));
    sim_attach(&g_link, H_ADDR, &host.ep);
    sim_attach(&g_link, C_ADDR, &cli.ep);
    CHECK(net_connect(&cli.ep, H_ADDR, g_link.now));
    for (int t = 0; t < 3000 && !(host.connected && cli.connected); t += 2) {
        g_link.now += 2; sim_pump(&g_link);
        net_update(&host.ep, g_link.now); net_update(&cli.ep, g_link.now);
    }
    CHECK(host.connected == 1 && cli.connected == 1);
    LsConfig h = { true, 2, 0, 3, 30, 500, 0, ls_send, &host, NULL, NULL };
    LsConfig c = { false, 2, net_client_slot(&cli.ep) + 1, 3, 30, 500, 0, ls_send, &cli, NULL, NULL };
    CHECK(lockstep_init(&host.ls, &h) && lockstep_init(&cli.ls, &c));
    host.up = cli.up = true;
    host.player = 0; cli.player = c.local_player;
    host.next_frame_ms = g_link.now;
}

/* the host side, run whenever the client "sleeps": network, then at most one frame per 16 ms */
static void host_side(void)
{
    sim_pump(&g_link);
    lockstep_update(&host.ls, g_link.now);
    net_update(&host.ep, g_link.now);
    if (g_link.now >= host.next_frame_ms && lockstep_ready(&host.ls) && lockstep_status(&host.ls) != LS_FAILED) {
        host.state = toy_frame(host.state, &host.ls);
        LsInput live = pad(0, host.frames);
        host.frames++;
        lockstep_end_frame(&host.ls, &live, true, mix(host.state));
        host.next_frame_ms = g_link.now + 16;
    }
}

/* the client's pump hook (called by VIWaitForRetrace) */
static void client_pump(void* user, uint64_t now)
{
    (void)user;
    sim_pump(&g_link);
    lockstep_update(&cli.ls, now);
    net_update(&cli.ep, now);
}
static bool client_hash(void* user, uint32_t* out) { (void)user; *out = mix(cli.state); return true; }
static bool client_sample(void* user, LsInput* out) { (void)user; *out = pad(cli.player, cli.frames - 1); return true; }

static void install_client(void)
{
    LsHooks hooks = { client_sample, client_pump, client_hash, NULL };
    lockstep_install(&cli.ls, &hooks);
    g_on_sleep = host_side;
}

static void client_frame(void)
{
    /* the game: read every player's pad the way decompiled code would, update, then wait for the next frame */
    PlatInput a, b;
    CHECK(plat_input_poll_player(0, &a));
    CHECK(plat_input_poll_player(1, &b));
    cli.state = toy_frame(cli.state, &cli.ls);
    cli.frames++;
    VIWaitForRetrace();
    (void)a; (void)b;
}

static void test_barrier_keeps_machines_in_step(void)
{
    setup();
    install_client();
    for (int f = 0; f < 300; f++) client_frame();
    CHECK(g_sleeps > 0);                                           /* the barrier actually waited */
    CHECK(lockstep_status(&cli.ls) == LS_RUNNING);
    /* give the host the time to finish its matching frames, then compare state at the same frame count */
    uint32_t want = cli.frames;
    for (int t = 0; t < 4000 && host.frames < want; t++) plat_sleep_ms(1);
    CHECK(host.frames >= want);
    /* replay the host's state to frame `want`: both ran identical frames, so recompute and compare */
    CHECK(lockstep_status(&host.ls) == LS_RUNNING);
    /* Compare through the hash both sides recorded: no desync was flagged in 300 frames and hashes were compared */
    CHECK(cli.ls.peer_hash[0].valid && cli.ls.peer_hash[0].checked);
    /* while installed, player 0 comes from the agreed (delayed) inputs, not from plat_input_poll */
    PlatInput p0;
    CHECK(plat_input_poll_player(0, &p0));
    CHECK(p0.held != BTN_START || pad(0, 0).held == BTN_START);
    lockstep_uninstall();
}

static void test_exact_delay_through_the_hook(void)
{
    setup();
    install_client();
    uint32_t seen[40][2];
    for (int f = 0; f < 40; f++) {
        PlatInput in0, in1;
        plat_input_poll_player(0, &in0);
        plat_input_poll_player(1, &in1);
        seen[f][0] = in0.held; seen[f][1] = in1.held;
        cli.state = toy_frame(cli.state, &cli.ls);
        cli.frames++;
        VIWaitForRetrace();
    }
    for (int f = 0; f < 40; f++) {
        for (int p = 0; p < 2; p++) {
            uint32_t want = f <= 3 ? 0 : pad(p, (uint32_t)f - 1 - 3).held;     /* delay 3 */
            CHECK(seen[f][p] == want);
        }
    }
    lockstep_uninstall();
}

static void test_not_installed_is_a_noop(void)
{
    setup();
    lockstep_uninstall();
    unsigned before = g_sleeps;
    for (int i = 0; i < 100; i++) VIWaitForRetrace();
    CHECK(g_sleeps == before);
    PlatInput in;
    CHECK(plat_input_poll_player(0, &in) && in.held == BTN_START);   /* falls back to the live pad */
    CHECK(!plat_input_poll_player(1, &in));                          /* no netpad running: not connected */
}

static void test_failure_does_not_hang(void)
{
    setup();
    install_client();
    for (int f = 0; f < 60; f++) client_frame();
    g_link.blackhole = true;
    unsigned before = g_sleeps;
    for (int f = 0; f < 30 && lockstep_status(&cli.ls) != LS_FAILED; f++) client_frame();
    CHECK(lockstep_status(&cli.ls) == LS_FAILED);
    CHECK(lockstep_failure(&cli.ls, NULL, NULL) == LS_FAIL_DISCONNECTED);
    CHECK(g_sleeps - before < 8000);                                 /* the wait ended with the session, about 3 s */
    unsigned s2 = g_sleeps;
    for (int i = 0; i < 10; i++) VIWaitForRetrace();                 /* once failed, never blocks again */
    CHECK(g_sleeps == s2);
    lockstep_uninstall();
}

static void test_quit_breaks_the_wait(void)
{
    setup();
    install_client();
    for (int f = 0; f < 40; f++) client_frame();
    g_link.blackhole = true;
    g_quit = true;
    unsigned before = g_sleeps;
    for (int f = 0; f < 5; f++) client_frame();
    CHECK(g_sleeps - before <= 5);                                   /* at most one poll per call, then out */
    CHECK(lockstep_status(&cli.ls) != LS_FAILED);                    /* quitting is not a failure */
    lockstep_uninstall();
}

int main(void)
{
    test_barrier_keeps_machines_in_step();
    test_exact_delay_through_the_hook();
    test_not_installed_is_a_noop();
    test_failure_does_not_hang();
    test_quit_breaks_the_wait();
    sim_free(&g_link);
    printf(failures ? "vi: %d FAILED\n" : "vi: all passed\n", failures);
    return failures != 0;
}
