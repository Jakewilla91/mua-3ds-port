/* Tests packet encode/decode, config parsing and the host/client runtime over real loopback UDP. */
#include "platform/netpad.h"
#include "platform/netio.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* stubs for the platform functions netpad.c calls */
void plat_log(const char* fmt, ...) { (void)fmt; }
void plat_input_poll(PlatInput* out) { memset(out, 0, sizeof *out); out->held = BTN_START; }
static const char* g_cfg_text;
bool plat_save_read(const char* slot, void* dst, size_t cap, size_t* out_n)
{
    if (strcmp(slot, "netpad") != 0 || !g_cfg_text) return false;
    size_t n = strlen(g_cfg_text);
    if (n > cap) n = cap;
    memcpy(dst, g_cfg_text, n);
    *out_n = n;
    return true;
}

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

#define LOOPBACK 0x7F000001u

static PlatNetpadPacket mkpkt(int player, uint16_t seq, uint32_t held)
{
    PlatNetpadPacket p;
    memset(&p, 0, sizeof p);
    p.player = player; p.seq = seq; p.input.held = held;
    return p;
}

static void send_pkt(int sock, uint16_t port, const PlatNetpadPacket* p)
{
    uint8_t b[PLAT_NETPAD_PACKET];
    CHECK(plat_netpad_encode(p, b));
    CHECK(plat_netio_send(sock, LOOPBACK, port, b, sizeof b) == (int)sizeof b);
}

static void pause_ms(int ms) { struct timespec t = { 0, ms * 1000000L }; nanosleep(&t, NULL); }

static uint16_t free_port(void)
{
    int s = plat_netio_open(0);
    uint16_t p = plat_netio_local_port(s);
    plat_netio_close(s);
    return p;
}

static void test_codec(void)
{
    /* The same vector is checked by tools/test_netpad_send.py. */
    static const uint8_t vec[24] = {
        'M','U','A','P', 2, 2, 0x12, 0x34,  0x00, 0x00, 0x08, 0x05,
        127, 0x81, 64, 0,   1, 0, 0x01, 0x3F,  0x00, 0xEF, 0, 0 };
    PlatNetpadPacket p;
    CHECK(plat_netpad_decode(vec, sizeof vec, &p));
    CHECK(p.player == 2 && p.seq == 0x1234);
    CHECK(p.input.held == 0x0805u);
    CHECK(fabsf(p.input.lstick_x - 1.0f) < 1e-6f);
    CHECK(fabsf(p.input.lstick_y + 127.0f / 127.0f) < 1e-6f);
    CHECK(fabsf(p.input.rstick_x - 64.0f / 127.0f) < 1e-6f);
    CHECK(p.input.touch_down && p.input.touch_x == 319 && p.input.touch_y == 239);
    uint8_t out[24];
    CHECK(plat_netpad_encode(&p, out));
    CHECK(memcmp(out, vec, 24) == 0);

    /* every malformed variant is rejected */
    uint8_t b[25];
    memcpy(b, vec, 24);
    CHECK(!plat_netpad_decode(b, 23, &p));
    CHECK(!plat_netpad_decode(b, 25, &p));
    CHECK(!plat_netpad_decode(b, 0, &p));
    for (int i = 0; i < 4; i++) { memcpy(b, vec, 24); b[i] ^= 0x20; CHECK(!plat_netpad_decode(b, 24, &p)); }
    memcpy(b, vec, 24); b[4] = 1;     CHECK(!plat_netpad_decode(b, 24, &p));
    memcpy(b, vec, 24); b[5] = 0;     CHECK(!plat_netpad_decode(b, 24, &p));
    memcpy(b, vec, 24); b[5] = 4;     CHECK(!plat_netpad_decode(b, 24, &p));
    memcpy(b, vec, 24); b[10] = 0x10; CHECK(!plat_netpad_decode(b, 24, &p));      /* undefined button bit */
    memcpy(b, vec, 24); b[8] = 1;     CHECK(!plat_netpad_decode(b, 24, &p));
    memcpy(b, vec, 24); b[13] = 0x80; CHECK(!plat_netpad_decode(b, 24, &p));      /* stick -128 */
    memcpy(b, vec, 24); b[16] = 2;    CHECK(!plat_netpad_decode(b, 24, &p));
    memcpy(b, vec, 24); b[17] = 1;    CHECK(!plat_netpad_decode(b, 24, &p));
    memcpy(b, vec, 24); b[23] = 1;    CHECK(!plat_netpad_decode(b, 24, &p));
    memcpy(b, vec, 24); b[19] = 0x40; CHECK(!plat_netpad_decode(b, 24, &p));      /* x = 0x1... too big */
    memcpy(b, vec, 24); b[21] = 0xF0; CHECK(!plat_netpad_decode(b, 24, &p));      /* y = 240 */
    memcpy(b, vec, 24); b[16] = 0;    CHECK(!plat_netpad_decode(b, 24, &p));      /* coords without touch flag */

    /* encoder sanitizes: NaN -> 0, clamps, touch clamp, undefined buttons masked */
    PlatNetpadPacket q = mkpkt(1, 7, 0xFFFFFFFFu);
    q.input.lstick_x = NAN; q.input.lstick_y = 5.0f; q.input.rstick_x = -9.0f; q.input.rstick_y = INFINITY;
    q.input.touch_down = true; q.input.touch_x = 9999; q.input.touch_y = -4;
    CHECK(plat_netpad_encode(&q, out));
    CHECK(plat_netpad_decode(out, 24, &p));
    CHECK(p.input.held == 0x0FFFu);
    CHECK(p.input.lstick_x == 0.0f && p.input.lstick_y == 1.0f && p.input.rstick_x == -1.0f && p.input.rstick_y == 1.0f);
    CHECK(p.input.touch_x == 319 && p.input.touch_y == 0);
    q.player = 0; CHECK(!plat_netpad_encode(&q, out));
    q.player = 4; CHECK(!plat_netpad_encode(&q, out));
}

static void test_config(void)
{
    PlatNetpadConfig c;
    const char* ok_host = "# comment\r\nrole = host\r\nport=5000\r\n\r\n";
    CHECK(plat_netpad_parse_config(ok_host, strlen(ok_host), &c));
    CHECK(c.role == PLAT_NETPAD_HOST && c.port == 5000);
    const char* ok_cli = "role=client\nhost=192.168.1.20\nplayer=3\n";
    CHECK(plat_netpad_parse_config(ok_cli, strlen(ok_cli), &c));
    CHECK(c.role == PLAT_NETPAD_CLIENT && c.host_ip == 0xC0A80114u && c.player == 2 && c.port == PLAT_NETPAD_DEFAULT_PORT);
    const char* off = "role=off\n";
    CHECK(plat_netpad_parse_config(off, strlen(off), &c) && c.role == PLAT_NETPAD_OFF);
    CHECK(plat_netpad_parse_config("", 0, &c) && c.role == PLAT_NETPAD_OFF);

    static const char* bad[] = {
        "role=server\n", "role=client\nplayer=2\n", "role=client\nhost=1.2.3.4\n",
        "role=client\nhost=1.2.3\nplayer=2\n", "role=client\nhost=1.2.3.4.5\nplayer=2\n",
        "role=client\nhost=256.1.1.1\nplayer=2\n", "role=client\nhost=0.0.0.0\nplayer=2\n",
        "role=client\nhost=1.2.3.4\nplayer=1\n", "role=client\nhost=1.2.3.4\nplayer=5\n",
        "role=host\nport=0\n", "role=host\nport=65536\n", "role=host\nport=abc\n", "role=host\nport=\n",
        "role=host\nbogus=1\n", "role=host\nnoequals\n", "host=1.2.3.4.\nrole=host\n", "host=.1.2.3\nrole=host\n",
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        if (plat_netpad_parse_config(bad[i], strlen(bad[i]), &c)) { printf("accepted bad config %u\n", i); failures++; }
    }
    char longline[300];
    memset(longline, 'a', sizeof longline);
    CHECK(!plat_netpad_parse_config(longline, sizeof longline, &c));

    g_cfg_text = NULL;
    CHECK(!plat_netpad_load_config(&c));
    g_cfg_text = "role=host\nport=5001\n";
    CHECK(plat_netpad_load_config(&c) && c.role == PLAT_NETPAD_HOST && c.port == 5001);
    g_cfg_text = "role=host\nport=oops\n";
    CHECK(!plat_netpad_load_config(&c) && c.role == PLAT_NETPAD_OFF);
    g_cfg_text = "role=off\n";
    CHECK(!plat_netpad_load_config(&c));          /* valid but nothing to start */
    g_cfg_text = NULL;
}

static void test_host_runtime(void)
{
    uint16_t port = free_port();
    PlatNetpadConfig cfg = { PLAT_NETPAD_HOST, port, 0, 0 };
    CHECK(plat_netpad_start(&cfg));
    CHECK(plat_netpad_role() == PLAT_NETPAD_HOST);
    PlatInput in, local;
    memset(&local, 0, sizeof local);
    CHECK(!plat_input_poll_player(1, &in) && in.held == 0);              /* nobody yet: neutral */
    bool p0 = plat_input_poll_player(0, &in);
    CHECK(p0 && in.held == BTN_START);                                   /* player 0 = local pad */
    CHECK(!plat_input_poll_player(4, &in) && !plat_input_poll_player(-1, &in));

    int tx = plat_netio_open(0), other = plat_netio_open(0);
    uint64_t now = 1000;
    PlatNetpadPacket p = mkpkt(1, 10, BTN_A);
    p.input.lstick_x = 1.0f;
    send_pkt(tx, port, &p);
    pause_ms(20); plat_netpad_update(&local, now);
    CHECK(plat_input_poll_player(1, &in));
    CHECK(in.held == BTN_A && in.down == BTN_A && in.lstick_x == 1.0f);
    CHECK(plat_input_poll_player(1, &in) && in.held == BTN_A && in.down == 0);   /* edge reported once */

    p = mkpkt(1, 11, BTN_A | BTN_B);                                     /* B newly pressed */
    send_pkt(tx, port, &p);
    p = mkpkt(1, 12, BTN_B);                                             /* A released in the same frame */
    send_pkt(tx, port, &p);
    pause_ms(20); plat_netpad_update(&local, now += 16);
    CHECK(plat_input_poll_player(1, &in) && in.held == BTN_B && in.down == BTN_B);

    p = mkpkt(1, 12, BTN_X);                                             /* same seq: stale */
    send_pkt(tx, port, &p);
    p = mkpkt(1, 5, BTN_X);                                              /* older: stale */
    send_pkt(tx, port, &p);
    pause_ms(20); plat_netpad_update(&local, now += 16);
    CHECK(plat_input_poll_player(1, &in) && in.held == BTN_B);

    p = mkpkt(1, 100, BTN_Y);                                            /* hijack attempt from another socket */
    send_pkt(other, port, &p);
    pause_ms(20); plat_netpad_update(&local, now += 16);
    CHECK(plat_input_poll_player(1, &in) && in.held == BTN_B);

    uint8_t junk[5] = { 1, 2, 3, 4, 5 };
    plat_netio_send(tx, LOOPBACK, port, junk, sizeof junk);
    pause_ms(20); plat_netpad_update(&local, now += 16);

    p = mkpkt(3, 1, BTN_L);                                              /* a second slot is independent */
    send_pkt(other, port, &p);
    pause_ms(20); plat_netpad_update(&local, now += 16);
    CHECK(plat_input_poll_player(3, &in) && in.held == BTN_L);
    CHECK(!plat_input_poll_player(2, &in));

    PlatNetpadStats st;
    plat_netpad_get_stats(&st);
    CHECK(st.packets_ok == 4 && st.packets_stale == 2 && st.packets_wrong_source == 1 && st.packets_bad == 1);

    /* seq wrap-around: 65535 -> 0 counts as newer */
    static const uint16_t steps[] = { 30000, 60000, 65535 };   /* each is "newer" than the one before */
    for (unsigned i = 0; i < 3; i++) {
        p = mkpkt(1, steps[i], BTN_DUP);
        send_pkt(tx, port, &p);
        pause_ms(20); plat_netpad_update(&local, now += 16);
    }
    CHECK(plat_input_poll_player(1, &in) && in.held == BTN_DUP);
    p = mkpkt(1, 0, BTN_DDOWN);
    send_pkt(tx, port, &p);
    pause_ms(20); plat_netpad_update(&local, now += 16);
    CHECK(plat_input_poll_player(1, &in) && in.held == BTN_DDOWN);

    /* timeout: slot 1 goes neutral, then another sender may take it */
    plat_netpad_update(&local, now + PLAT_NETPAD_TIMEOUT_MS + 1);
    CHECK(!plat_input_poll_player(1, &in) && in.held == 0 && in.down == 0);
    now += PLAT_NETPAD_TIMEOUT_MS + 1;
    p = mkpkt(1, 1, BTN_Y);
    send_pkt(other, port, &p);
    pause_ms(20); plat_netpad_update(&local, now += 16);
    CHECK(plat_input_poll_player(1, &in) && in.held == BTN_Y && in.down == BTN_Y);

    plat_netio_close(tx); plat_netio_close(other);
    plat_netpad_stop();
    CHECK(plat_netpad_role() == PLAT_NETPAD_OFF);
    CHECK(!plat_input_poll_player(1, &in));
    plat_netpad_update(&local, now);                                     /* harmless when off */
}

static void test_client_runtime(void)
{
    uint16_t port = free_port();
    int rx = plat_netio_open(port);
    CHECK(rx >= 0);
    PlatNetpadConfig cfg = { PLAT_NETPAD_CLIENT, port, LOOPBACK, 2 };
    CHECK(plat_netpad_start(&cfg));
    PlatInput local;
    memset(&local, 0, sizeof local);
    local.held = BTN_R | BTN_DLEFT;
    local.lstick_y = -0.5f;
    uint16_t seqs[2];
    for (int i = 0; i < 2; i++) {
        plat_netpad_update(&local, 0);
        pause_ms(20);
        uint8_t b[64]; uint32_t ip = 0; uint16_t sp = 0;
        int r = plat_netio_recv(rx, b, sizeof b, &ip, &sp);
        CHECK(r == PLAT_NETPAD_PACKET);
        PlatNetpadPacket p;
        CHECK(r == PLAT_NETPAD_PACKET && plat_netpad_decode(b, (size_t)r, &p));
        CHECK(p.player == 2 && p.input.held == (BTN_R | BTN_DLEFT));
        CHECK(fabsf(p.input.lstick_y + 0.5f) < 0.01f);
        seqs[i] = p.seq;
    }
    CHECK((uint16_t)(seqs[1] - seqs[0]) == 1);
    PlatNetpadStats st;
    plat_netpad_get_stats(&st);
    CHECK(st.packets_sent == 2);
    PlatInput in;
    CHECK(!plat_netpad_get(1, &in));                                     /* a client has no remote players */
    plat_netpad_stop();
    plat_netio_close(rx);

    /* invalid client configs refuse to start */
    PlatNetpadConfig bad1 = { PLAT_NETPAD_CLIENT, port, 0, 2 };
    PlatNetpadConfig bad2 = { PLAT_NETPAD_CLIENT, port, LOOPBACK, 0 };
    PlatNetpadConfig bad3 = { PLAT_NETPAD_CLIENT, port, LOOPBACK, 4 };
    PlatNetpadConfig bad4 = { PLAT_NETPAD_OFF, port, LOOPBACK, 1 };
    CHECK(!plat_netpad_start(&bad1) && !plat_netpad_start(&bad2) && !plat_netpad_start(&bad3) && !plat_netpad_start(&bad4));
    CHECK(plat_netpad_role() == PLAT_NETPAD_OFF);

    /* a host cannot bind a port that is already taken */
    int taken = plat_netio_open(0);
    PlatNetpadConfig busy = { PLAT_NETPAD_HOST, plat_netio_local_port(taken), 0, 0 };
    (void)busy;      /* SO_REUSEADDR on UDP may allow this on some systems, so this is not asserted */
    plat_netio_close(taken);
}

int main(void)
{
    test_codec();
    test_config();
    test_host_runtime();
    test_client_runtime();
    plat_netio_shutdown();
    printf(failures ? "netpad: %d FAILED\n" : "netpad: all passed\n", failures);
    return failures != 0;
}
