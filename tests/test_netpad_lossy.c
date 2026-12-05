/* netpad under a hostile network: loss (independent and bursty), duplication, reordering, jitter, corruption,
 * truncation and outages, on a simulated network with virtual time (netio_sim.c). The host runtime is the code under
 * test; the remote pads are scripted senders. 60 frames per second. */
#include "platform/netpad.h"
#include "platform/netio.h"
#include "netio_sim.h"
#include <stdio.h>
#include <string.h>

void plat_log(const char* fmt, ...) { (void)fmt; }
void plat_input_poll(PlatInput* out) { memset(out, 0, sizeof *out); }
bool plat_save_read(const char* slot, void* dst, size_t cap, size_t* out_n) { (void)slot; (void)dst; (void)cap; (void)out_n; return false; }

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

#define HOST_IP 0x0A000001u
#define PORT    4950
#define FRAME_MS 16

static uint64_t g_now;
static PlatInput g_local;

static void begin(uint64_t seed)
{
    nsim_reset(seed);
    g_now = 1000;
    nsim_set_time(g_now);
    nsim_set_next_ip(HOST_IP);
    PlatNetpadConfig cfg = { PLAT_NETPAD_HOST, PORT, 0, 0 };
    CHECK(plat_netpad_start(&cfg));
}
static void end(void) { plat_netpad_stop(); plat_netio_shutdown(); }

static int client(uint32_t ip) { nsim_set_next_ip(ip); int s = plat_netio_open(0); CHECK(s >= 0); return s; }

static void send_state(int sock, int player, uint16_t seq, uint32_t held, int touch_x)
{
    PlatNetpadPacket p;
    memset(&p, 0, sizeof p);
    p.player = player; p.seq = seq; p.input.held = held;
    p.input.touch_down = touch_x >= 0; p.input.touch_x = touch_x >= 0 ? touch_x : 0;
    uint8_t b[PLAT_NETPAD_PACKET];
    CHECK(plat_netpad_encode(&p, b));
    plat_netio_send(sock, HOST_IP, PORT, b, sizeof b);
}

/* one frame: time moves, the host updates */
static void host_frame(void)
{
    g_now += FRAME_MS;
    nsim_set_time(g_now);
    plat_netpad_update(&g_local, g_now);
}

static void rough_network(ImpairParams* p)
{
    p->loss_permille = 200; p->dup_permille = 200; p->delay_min_ms = 5; p->delay_max_ms = 60;
    p->reorder_permille = 200; p->reorder_extra_ms = 80;
    p->burst_enter_permille = 20; p->burst_leave_permille = 150; p->burst_loss_permille = 900;
}

/* The state the host reports must never go backwards or run ahead of what was sent, whatever the network does. */
static void test_state_never_regresses(void)
{
    for (uint64_t seed = 1; seed <= 6; seed++) {
        begin(seed);
        rough_network(nsim_params());
        int c = client(0x0A000002u);
        int last_seen = -1, seen_updates = 0;
        PlatInput in;
        for (int f = 0; f < 300; f++) {
            send_state(c, 1, (uint16_t)(f + 1), 0, f);               /* seq f+1 carries touch x = f */
            host_frame();
            if (plat_input_poll_player(1, &in) && in.touch_down) {
                CHECK(in.touch_x >= last_seen);                        /* never an older state than one already shown */
                CHECK(in.touch_x <= f);                                /* never a state that was not sent yet */
                if (in.touch_x > last_seen) seen_updates++;
                last_seen = in.touch_x;
            }
        }
        for (int f = 0; f < 40; f++) host_frame();                    /* let everything in flight land */
        PlatNetpadStats st;
        plat_netpad_get_stats(&st);
        CHECK(last_seen > 250);                                        /* it kept up (roughly 1 in 3 packets lost or late) */
        CHECK(seen_updates > 100);
        CHECK(st.packets_stale > 0);                                   /* reordering and duplicates really happened */
        /* every datagram that arrived is accounted for exactly once */
        CHECK(st.packets_ok + st.packets_stale + st.packets_bad + st.packets_wrong_source == nsim_delivered());
        CHECK(nsim_in_flight() == 0);
        end();
    }
}

/* A press is lost only if every packet that carries it is lost: measure it, so the documented limit is a number. */
static int press_seen_percent(int frames_pressed, int loss, int jitter_ms, int trials)
{
    int seen = 0;
    for (int t = 0; t < trials; t++) {
        PlatInput in;
        begin(100 + (uint64_t)t);
        nsim_params()->loss_permille = loss;
        nsim_params()->delay_min_ms = 5; nsim_params()->delay_max_ms = 5 + jitter_ms;
        int c = client(0x0A000002u);
        uint16_t seq = 0;
        for (int f = 0; f < 4; f++) { send_state(c, 1, ++seq, 0, -1); host_frame(); plat_input_poll_player(1, &in); }
        bool got = false;
        for (int f = 0; f < frames_pressed + 8; f++) {
            send_state(c, 1, ++seq, f < frames_pressed ? BTN_A : 0, -1);
            host_frame();
            if (plat_input_poll_player(1, &in) && (in.down & BTN_A)) got = true;
        }
        seen += got;
        end();
    }
    return seen * 100 / trials;
}

static void test_short_presses(void)
{
    int one = press_seen_percent(1, 300, 25, 400), three = press_seen_percent(3, 300, 25, 400), ten = press_seen_percent(10, 300, 25, 400);
    int clean = press_seen_percent(1, 0, 0, 50), jitter = press_seen_percent(1, 0, 25, 400);
    printf("netpad press seen: 30%% loss + jitter: 1 frame %d%%, 3 frames %d%%, 10 frames %d%%; "
           "no loss, steady delay: %d%%; no loss, 25 ms jitter: 1 frame %d%%\n", one, three, ten, clean, jitter);
    CHECK(clean == 100);
    /* With jitter larger than a frame, a press packet and the release behind it can swap places; the late press is then
     * stale and a one-frame press disappears even though nothing was lost. Longer presses survive. */
    CHECK(jitter >= 80 && jitter < 100);
    CHECK(one >= 50 && one <= 80);
    CHECK(three >= 90);
    CHECK(ten >= 99);
}

/* No checksum: some corrupted datagrams still decode. Never a crash and always inside the valid ranges; the count of
 * corrupted datagrams that were ACCEPTED is a measured fact the docs carry. */
typedef struct { unsigned mutated, mutated_accepted, truncated_accepted; } Hooked;
static void hook(const uint8_t* d, size_t n, bool mutated, void* u)
{
    Hooked* h = (Hooked*)u;
    if (!mutated) return;
    h->mutated++;
    PlatNetpadPacket p;
    if (plat_netpad_decode(d, n, &p)) { h->mutated_accepted++; if (n != PLAT_NETPAD_PACKET) h->truncated_accepted++; }
}

static void test_corruption(void)
{
    begin(77);
    nsim_params()->corrupt_permille = 300; nsim_params()->truncate_permille = 100;
    nsim_params()->delay_min_ms = 5; nsim_params()->delay_max_ms = 30;
    Hooked h;
    memset(&h, 0, sizeof h);
    nsim_set_hook(hook, &h);
    int c = client(0x0A000002u);
    PlatInput in;
    for (int f = 0; f < 3000; f++) {
        send_state(c, 1, (uint16_t)(f + 1), (f & 1) ? BTN_A : BTN_B, f % 320);
        host_frame();
        if (plat_input_poll_player(1, &in)) {
            CHECK(in.held == (in.held & 0xFFF));                       /* only defined buttons */
            CHECK(in.lstick_x >= -1.0f && in.lstick_x <= 1.0f && in.lstick_y >= -1.0f && in.lstick_y <= 1.0f);
            CHECK(in.rstick_x >= -1.0f && in.rstick_x <= 1.0f && in.rstick_y >= -1.0f && in.rstick_y <= 1.0f);
            CHECK(in.touch_x >= 0 && in.touch_x < 320 && in.touch_y >= 0 && in.touch_y < 240);
        }
    }
    PlatNetpadStats st;
    plat_netpad_get_stats(&st);
    CHECK(h.mutated > 500);
    CHECK(h.truncated_accepted == 0);                                  /* a short datagram is never accepted */
    CHECK(st.packets_bad >= h.mutated - h.mutated_accepted);           /* every rejected one was counted */
    printf("netpad corruption: %u mutated datagrams delivered, %u of them still decoded and were accepted (%u%%)\n",
           h.mutated, h.mutated_accepted, h.mutated ? h.mutated_accepted * 100 / h.mutated : 0u);
    end();
}

/* Outages: the slot times out to neutral, comes back when packets return, nobody else can take it meanwhile. */
static void test_outage_and_reconnect(void)
{
    begin(5);
    nsim_params()->delay_min_ms = 5; nsim_params()->delay_max_ms = 20;
    int c = client(0x0A000002u), other = client(0x0A000003u);
    uint64_t t0 = g_now;
    nsim_params()->outages = 1;
    nsim_params()->outage[0].from_ms = t0 + 2000; nsim_params()->outage[0].to_ms = t0 + 5000;
    nsim_params()->outage[0].sender_mask = 1u << c;                    /* one-way: only the client is cut off */
    PlatInput in;
    uint16_t seq = 0;
    bool was_connected_before = false, went_neutral = false, back = false, intruder_in = false;
    for (int f = 0; f < 600; f++) {
        send_state(c, 1, ++seq, BTN_A, -1);
        if (g_now > t0 + 3500 && g_now < t0 + 4000) send_state(other, 1, (uint16_t)(seq + 50), BTN_X, -1);   /* tries the free slot */
        host_frame();
        bool conn = plat_input_poll_player(1, &in);
        if (g_now < t0 + 2000 && conn) was_connected_before = true;
        if (g_now > t0 + 2000 + PLAT_NETPAD_TIMEOUT_MS + 100 && g_now < t0 + 3500) {
            if (!conn && in.held == 0 && in.down == 0) went_neutral = true;
        }
        if (g_now > t0 + 3600 && g_now < t0 + 5000) {
            if (conn && (in.held & BTN_X)) intruder_in = true;
        }
        if (g_now > t0 + 5200 && conn && (in.held & BTN_A)) back = true;
    }
    CHECK(was_connected_before && went_neutral && back);
    /* While the real player is silent the slot is genuinely free, so another sender may take it: that is the documented
     * (unauthenticated) behavior. The test pins it down so a change shows up. */
    CHECK(intruder_in);
    end();
}

/* A spoofed source interleaved with the real sender never gets in while the slot is live, under any reordering. */
static void test_spoof_interleaved(void)
{
    begin(9);
    rough_network(nsim_params());
    nsim_params()->loss_permille = 50;
    int c = client(0x0A000002u), evil = client(0x0A000009u);
    PlatInput in;
    uint16_t seq = 0;
    for (int f = 0; f < 400; f++) {
        send_state(c, 1, ++seq, BTN_A, -1);
        if (f > 5) send_state(evil, 1, (uint16_t)(seq + 100), BTN_Y, -1);
        host_frame();
        if (plat_input_poll_player(1, &in) && f > 40) CHECK(!(in.held & BTN_Y));
    }
    PlatNetpadStats st;
    plat_netpad_get_stats(&st);
    CHECK(st.packets_wrong_source > 100);
    end();
}

int main(void)
{
    memset(&g_local, 0, sizeof g_local);
    test_state_never_regresses();
    test_short_presses();
    test_corruption();
    test_outage_and_reconnect();
    test_spoof_interleaved();
    printf(failures ? "netpad_lossy: %d FAILED\n" : "netpad_lossy: all passed\n", failures);
    return failures != 0;
}
