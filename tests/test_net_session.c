/* Tests the net session layer against a simulated bad network. */
#include "net/session.h"
#include "simlink.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

#define APP_ID 0xC0FFEEu
#define MAX_LOG 100000

typedef struct World World;
typedef struct {
    World*      w;
    int         id;
    NetEndpoint ep;
    SimPort     port;
    uint32_t    rng;
    int         connected_calls, disconnected_calls;
    NetReason   last_reason;
    int         last_peer;
    /* received traffic */
    uint32_t*   rel_idx;  int rel_n;  bool rel_bad;
    uint32_t    unrel_seen_n, unrel_dups, unrel_bad;
    unsigned char* unrel_seen;
    int         rel_calls_total;
} Node;

struct World {
    SimLink link;
    Node host, c1, c2;
    int  wrap_base;                 /* if nonzero: poke sequence counters near wrap when c1 connects */
};

static const NetAddr HOST_ADDR = { 0x0A000001u, 4950 };
static const NetAddr C1_ADDR   = { 0x0A000002u, 5001 };
static const NetAddr C2_ADDR   = { 0x0A000003u, 5002 };

static uint32_t node_rand(void* u) { Node* n = (Node*)u; n->rng ^= n->rng << 13; n->rng ^= n->rng >> 17; n->rng ^= n->rng << 5; return n->rng; }

/* test payload: u32 index + filler derived from the index */
static size_t make_msg(uint32_t idx, uint8_t* out, size_t max_len)
{
    size_t len = 4 + (idx * 7u) % 200u;
    if (len > max_len) len = max_len;
    out[0] = (uint8_t)(idx >> 24); out[1] = (uint8_t)(idx >> 16); out[2] = (uint8_t)(idx >> 8); out[3] = (uint8_t)idx;
    for (size_t i = 4; i < len; i++) out[i] = (uint8_t)(idx * 31u + i);
    return len;
}
static bool check_msg(const uint8_t* d, size_t n, uint32_t* idx_out)
{
    if (n < 4) return false;
    uint32_t idx = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | d[3];
    uint8_t exp[NET_MAX_RELIABLE_MSG];
    size_t len = make_msg(idx, exp, sizeof exp);
    *idx_out = idx;
    return len == n && memcmp(exp, d, n) == 0;
}

static void on_connected(void* u, int peer)
{
    Node* n = (Node*)u;
    n->connected_calls++;
    n->last_peer = peer;
    World* w = n->w;
    if (w->wrap_base && n == &w->c1) {      /* nothing has been sent yet: start every counter near the wrap */
        uint16_t b = (uint16_t)w->wrap_base;
        NetPeer* cp = &w->c1.ep.peers[0];
        NetPeer* hp = &w->host.ep.peers[0];
        cp->send_seq = b; cp->rel_next_seq = b; hp->have_recv = true; hp->recv_latest = b; hp->recv_bits = 0; hp->rel_expected = b;
        hp->send_seq = b; hp->rel_next_seq = b; cp->have_recv = true; cp->recv_latest = b; cp->recv_bits = 0; cp->rel_expected = b;
    }
}
static void on_disconnected(void* u, int peer, NetReason r)
{
    Node* n = (Node*)u;
    n->disconnected_calls++;
    n->last_reason = r;
    n->last_peer = peer;
}
static void on_reliable(void* u, int peer, const uint8_t* d, size_t len)
{
    Node* n = (Node*)u;
    (void)peer;
    n->rel_calls_total++;
    uint32_t idx;
    if (!check_msg(d, len, &idx)) { n->rel_bad = true; return; }
    if (n->rel_n < MAX_LOG) n->rel_idx[n->rel_n++] = idx;
}
static void on_unreliable(void* u, int peer, uint8_t ch, const uint8_t* d, size_t len)
{
    Node* n = (Node*)u;
    (void)peer;
    uint32_t idx;
    if (ch != 7 || !check_msg(d, len, &idx) || idx >= 100000) { n->unrel_bad++; return; }
    if (n->unrel_seen[idx]) n->unrel_dups++; else { n->unrel_seen[idx] = 1; n->unrel_seen_n++; }
}

static void node_setup(World* w, Node* n, int id, NetRole role, NetAddr addr, int max_peers, uint32_t app_id)
{
    memset(&n->ep, 0, sizeof n->ep);
    n->w = w; n->id = id; n->port.link = &w->link; n->port.self = addr; n->rng = 0x9E3779B9u * (uint32_t)(id + 1);
    n->connected_calls = n->disconnected_calls = 0; n->last_reason = NET_REASON_NONE;
    if (!n->rel_idx) n->rel_idx = (uint32_t*)calloc(MAX_LOG, sizeof(uint32_t));
    if (!n->unrel_seen) n->unrel_seen = (unsigned char*)calloc(100000, 1);
    n->rel_n = 0; n->rel_bad = false; n->unrel_seen_n = n->unrel_dups = n->unrel_bad = 0; n->rel_calls_total = 0;
    memset(n->unrel_seen, 0, 100000);
    NetConfig cfg = { role, max_peers, app_id, 3000, 5000, 250, sim_send, &n->port, node_rand, n };
    NetCallbacks cb = { on_connected, on_disconnected, on_reliable, on_unreliable };
    CHECK(net_init(&n->ep, &cfg, &cb, n));
    sim_attach(&w->link, addr, &n->ep);
}

static void world_init(World* w, uint64_t seed, int host_peers)
{
    memset(w, 0, sizeof *w);
    sim_init(&w->link, seed);
    w->link.now = 1000;
    node_setup(w, &w->host, 0, NET_ROLE_HOST, HOST_ADDR, host_peers, APP_ID);
    node_setup(w, &w->c1, 1, NET_ROLE_CLIENT, C1_ADDR, 1, APP_ID);
    node_setup(w, &w->c2, 2, NET_ROLE_CLIENT, C2_ADDR, 1, APP_ID);
}
static void world_free(World* w)
{
    sim_free(&w->link);
    free(w->host.rel_idx); free(w->c1.rel_idx); free(w->c2.rel_idx);
    free(w->host.unrel_seen); free(w->c1.unrel_seen); free(w->c2.unrel_seen);
}

static void step(World* w, int ms)
{
    w->link.now += (uint64_t)ms;
    sim_pump(&w->link);
    net_update(&w->host.ep, w->link.now);
    net_update(&w->c1.ep, w->link.now);
    net_update(&w->c2.ep, w->link.now);
}
static void run(World* w, int total_ms) { for (int t = 0; t < total_ms; t += 5) step(w, 5); }

static bool connect_c1(World* w, int max_ms)
{
    CHECK(net_connect(&w->c1.ep, HOST_ADDR, w->link.now));
    for (int t = 0; t < max_ms; t += 5) {
        step(w, 5);
        if (w->c1.connected_calls && w->host.connected_calls) return true;
    }
    return false;
}

/* ------------------------------------------------------------------ tests */
static void test_seq_helper(void)
{
    CHECK(net_seq_newer(1, 0));
    CHECK(!net_seq_newer(0, 1));
    CHECK(!net_seq_newer(5, 5));
    CHECK(net_seq_newer(0, 65535));
    CHECK(!net_seq_newer(65535, 0));
    CHECK(net_seq_newer(100, 65500));
    CHECK(!net_seq_newer(32768, 0) || !net_seq_newer(0, 32768));   /* exactly half the range is never "newer" both ways */
}

static void test_bad_config(void)
{
    NetEndpoint ep;
    NetCallbacks cb = { 0 };
    NetConfig good = { NET_ROLE_HOST, 1, 1, 1000, 1000, 100, sim_send, NULL, node_rand, NULL };
    CHECK(net_init(&ep, &good, &cb, NULL));
    NetConfig c = good; c.send = NULL;       CHECK(!net_init(&ep, &c, &cb, NULL));
    c = good; c.rand32 = NULL;               CHECK(!net_init(&ep, &c, &cb, NULL));
    c = good; c.max_peers = 0;               CHECK(!net_init(&ep, &c, &cb, NULL));
    c = good; c.max_peers = NET_MAX_PEERS + 1; CHECK(!net_init(&ep, &c, &cb, NULL));
    c = good; c.timeout_ms = 0;              CHECK(!net_init(&ep, &c, &cb, NULL));
    c = good; c.connect_timeout_ms = 0;      CHECK(!net_init(&ep, &c, &cb, NULL));
    c = good; c.keepalive_ms = 0;            CHECK(!net_init(&ep, &c, &cb, NULL));
    CHECK(!net_init(&ep, &good, NULL, NULL));
    NetPeerInfo pi;
    CHECK(!net_peer_info(&ep, 5, &pi) && !net_peer_info(&ep, -1, &pi));
    CHECK(!net_send_reliable(&ep, 0, "x", 1));        /* nobody connected */
    CHECK(!net_connect(&ep, HOST_ADDR, 0));           /* a host cannot connect */
}

static void test_handshake_clean(void)
{
    static World w; world_init(&w, 1, 1);
    CHECK(connect_c1(&w, 1000));
    CHECK(w.c1.connected_calls == 1 && w.host.connected_calls == 1);
    CHECK(w.host.last_peer == 0 && w.c1.last_peer == 0);
    NetPeerInfo pi;
    CHECK(net_peer_info(&w.c1.ep, 0, &pi) && pi.state == NET_STATE_CONNECTED);
    CHECK(net_peer_info(&w.host.ep, 0, &pi) && pi.state == NET_STATE_CONNECTED);
    CHECK(w.host.ep.peers[0].session == w.c1.ep.peers[0].session && w.c1.ep.peers[0].session != 0);
    run(&w, 2000);
    CHECK(w.c1.connected_calls == 1 && w.host.connected_calls == 1);          /* once only */
    CHECK(w.c1.disconnected_calls == 0 && w.host.disconnected_calls == 0);
    CHECK(!net_connect(&w.c1.ep, HOST_ADDR, w.link.now));                     /* already connected */
    CHECK(w.link.oversize == 0 && w.link.max_len <= NET_MAX_DATAGRAM);
    world_free(&w);
}

static void test_handshake_lossy(void)
{
    for (int loss = 100; loss <= 500; loss += 200) {
        for (uint64_t seed = 1; seed <= 20; seed++) {
            static World w; world_init(&w, seed * 7919, 1);
            w.link.loss_permille = loss; w.link.dup_permille = 100; w.link.delay_min_ms = 5; w.link.delay_max_ms = 60;
            bool ok = connect_c1(&w, 4500);
            CHECK(ok || w.c1.disconnected_calls == 0 || w.c1.last_reason == NET_REASON_TIMEOUT);
            if (ok) { CHECK(w.c1.connected_calls == 1 && w.host.connected_calls == 1); }
            world_free(&w);
        }
    }
    /* at 30% loss almost every attempt succeeds within 5 s (each exchange is retried every 250 ms) */
    int ok_count = 0;
    for (uint64_t seed = 1; seed <= 20; seed++) {
        static World w; world_init(&w, seed * 104729, 1);
        w.link.loss_permille = 300;
        if (connect_c1(&w, 4500)) ok_count++;
        world_free(&w);
    }
    CHECK(ok_count >= 19);
}

static void test_handshake_blackhole(void)
{
    static World w; world_init(&w, 3, 1);
    w.link.blackhole = true;
    CHECK(net_connect(&w.c1.ep, HOST_ADDR, w.link.now));
    run(&w, 5200);
    CHECK(w.c1.connected_calls == 0 && w.c1.disconnected_calls == 1 && w.c1.last_reason == NET_REASON_TIMEOUT);
    NetPeerInfo pi;
    CHECK(net_peer_info(&w.c1.ep, 0, &pi) && pi.state == NET_STATE_CLOSED);
    CHECK(w.host.connected_calls == 0);
    /* it can try again once the network is back */
    w.link.blackhole = false;
    CHECK(net_connect(&w.c1.ep, HOST_ADDR, w.link.now));
    for (int t = 0; t < 1000 && !w.c1.connected_calls; t += 5) step(&w, 5);
    CHECK(w.c1.connected_calls == 1 && w.host.connected_calls == 1);
    world_free(&w);
}

static void test_reject_full_and_version(void)
{
    static World w; world_init(&w, 5, 1);
    CHECK(connect_c1(&w, 1000));
    CHECK(net_connect(&w.c2.ep, HOST_ADDR, w.link.now));
    run(&w, 1000);
    CHECK(w.c2.connected_calls == 0 && w.c2.disconnected_calls == 1 && w.c2.last_reason == NET_REASON_REJECTED_FULL);
    CHECK(w.host.connected_calls == 1 && w.host.disconnected_calls == 0);     /* player 2's connection untouched */
    CHECK(w.c1.disconnected_calls == 0);
    world_free(&w);

    static World v; world_init(&v, 6, 1);
    node_setup(&v, &v.c2, 2, NET_ROLE_CLIENT, C2_ADDR, 1, APP_ID + 1);
    CHECK(net_connect(&v.c2.ep, HOST_ADDR, v.link.now));
    run(&v, 1000);
    CHECK(v.c2.connected_calls == 0 && v.c2.last_reason == NET_REASON_REJECTED_VERSION);
    CHECK(v.host.connected_calls == 0);
    world_free(&v);

    /* two slots: both clients fit; a third would not */
    static World t; world_init(&t, 7, 2);
    CHECK(net_connect(&t.c1.ep, HOST_ADDR, t.link.now));
    CHECK(net_connect(&t.c2.ep, HOST_ADDR, t.link.now));
    run(&t, 1500);
    CHECK(t.c1.connected_calls == 1 && t.c2.connected_calls == 1 && t.host.connected_calls == 2);
    CHECK(t.host.ep.peers[0].active && t.host.ep.peers[1].active);
    CHECK(t.host.ep.peers[0].session != t.host.ep.peers[1].session);
    world_free(&t);
}

static void test_handshake_spoofing(void)
{
    static World w; world_init(&w, 11, 1);
    uint8_t b[NET_HEADER_SIZE + 8];
    memset(b, 0, sizeof b);
    b[0] = 'M'; b[1] = 'N'; b[2] = NET_PROTOCOL_VERSION; b[3] = 3;          /* CONNECT, never said hello, guessed cookie */
    b[NET_HEADER_SIZE + 3] = 5; b[NET_HEADER_SIZE + 7] = 9;
    unsigned sent_before = w.link.sent;
    net_receive(&w.host.ep, &C2_ADDR, b, sizeof b, w.link.now);
    CHECK(!w.host.ep.peers[0].active && w.host.connected_calls == 0);
    CHECK(w.link.sent == sent_before);                                       /* no reply for a bad cookie */

    /* a real HELLO gets a challenge; a CONNECT with the wrong cookie is still ignored */
    uint8_t hello[NET_HEADER_SIZE + 8];
    memset(hello, 0, sizeof hello);
    hello[0] = 'M'; hello[1] = 'N'; hello[2] = NET_PROTOCOL_VERSION; hello[3] = 1;
    hello[NET_HEADER_SIZE + 3] = 42;                                                       /* nonce = 42 */
    hello[NET_HEADER_SIZE + 5] = 0xC0; hello[NET_HEADER_SIZE + 6] = 0xFF; hello[NET_HEADER_SIZE + 7] = 0xEE;          /* app_id = APP_ID */
    net_receive(&w.host.ep, &C2_ADDR, hello, sizeof hello, w.link.now);
    CHECK(w.link.sent == sent_before + 1);                                   /* the challenge */
    memset(b, 0, sizeof b);
    b[0] = 'M'; b[1] = 'N'; b[2] = NET_PROTOCOL_VERSION; b[3] = 3; b[NET_HEADER_SIZE + 3] = 42; b[NET_HEADER_SIZE + 4] = 0x12; b[NET_HEADER_SIZE + 5] = 0x34;
    net_receive(&w.host.ep, &C2_ADDR, b, sizeof b, w.link.now);
    CHECK(!w.host.ep.peers[0].active && w.link.sent == sent_before + 1);

    /* right cookie from a different address than the one that said hello: ignored */
    SimRecord* rec = &w.link.record[w.link.record_count - 1];
    NetAddr other = { 0x0A0000FFu, 9999 };
    memset(b, 0, sizeof b);
    b[0] = 'M'; b[1] = 'N'; b[2] = NET_PROTOCOL_VERSION; b[3] = 3;
    memcpy(b + NET_HEADER_SIZE, rec->data + NET_HEADER_SIZE, 8);                                       /* nonce and cookie from the CHALLENGE */
    net_receive(&w.host.ep, &other, b, sizeof b, w.link.now);
    CHECK(!w.host.ep.peers[0].active);
    net_receive(&w.host.ep, &C2_ADDR, b, sizeof b, w.link.now);              /* from the right address: accepted */
    CHECK(w.host.ep.peers[0].active && w.host.connected_calls == 1);
    world_free(&w);
}

/* A flood of HELLOs from more addresses than the host remembers (NET_PENDING_MAX half-open handshakes): the oldest are
 * forgotten, nothing crashes, and a client that answers its challenge in time still gets in. A forgotten one is ignored. */
static void test_pending_eviction(void)
{
    static World w; world_init(&w, 12, 1);
    enum { N = NET_PENDING_MAX + 2 };
    uint32_t cookie_body[N][2];
    NetAddr addr[N];
    for (int i = 0; i < N; i++) {
        addr[i].ip = 0x0A000100u + (uint32_t)i; addr[i].port = (uint16_t)(5000 + i);
        uint8_t hello[NET_HEADER_SIZE + 8];
        memset(hello, 0, sizeof hello);
        hello[0] = 'M'; hello[1] = 'N'; hello[2] = NET_PROTOCOL_VERSION; hello[3] = 1;
        hello[NET_HEADER_SIZE + 3] = (uint8_t)(100 + i);                                    /* nonce */
        hello[NET_HEADER_SIZE + 5] = 0xC0; hello[NET_HEADER_SIZE + 6] = 0xFF; hello[NET_HEADER_SIZE + 7] = 0xEE;
        unsigned before = w.link.sent;
        net_receive(&w.host.ep, &addr[i], hello, sizeof hello, w.link.now + (uint64_t)i * 10);   /* all inside the expiry window */
        CHECK(w.link.sent == before + 1);                                                    /* every hello is answered with a challenge */
        SimRecord* rec = &w.link.record[w.link.record_count - 1];
        memcpy(cookie_body[i], rec->data + NET_HEADER_SIZE, 8);
    }
    uint64_t t = w.link.now + (uint64_t)N * 10;
    uint8_t c[NET_HEADER_SIZE + 8];
    for (int i = 0; i < 2; i++) {                                                           /* the two oldest were evicted */
        memset(c, 0, sizeof c);
        c[0] = 'M'; c[1] = 'N'; c[2] = NET_PROTOCOL_VERSION; c[3] = 3;
        memcpy(c + NET_HEADER_SIZE, cookie_body[i], 8);
        net_receive(&w.host.ep, &addr[i], c, sizeof c, t);
        CHECK(!w.host.ep.peers[0].active && w.host.connected_calls == 0);
    }
    memset(c, 0, sizeof c);
    c[0] = 'M'; c[1] = 'N'; c[2] = NET_PROTOCOL_VERSION; c[3] = 3;
    memcpy(c + NET_HEADER_SIZE, cookie_body[N - 1], 8);                                     /* the newest still holds its place */
    net_receive(&w.host.ep, &addr[N - 1], c, sizeof c, t);
    CHECK(w.host.ep.peers[0].active && w.host.connected_calls == 1);
    world_free(&w);
}

static void feed_reliable(World* w, Node* from, int peer, uint32_t* next, uint32_t total)
{
    uint8_t buf[NET_MAX_RELIABLE_MSG];
    (void)w;
    while (*next < total) {
        size_t len = make_msg(*next, buf, sizeof buf);
        if (!net_send_reliable(&from->ep, peer, buf, len)) break;
        (*next)++;
    }
}

static void check_in_order(const Node* n, uint32_t total)
{
    CHECK(!n->rel_bad);
    CHECK((uint32_t)n->rel_n == total);
    bool ordered = true;
    for (uint32_t i = 0; i < (uint32_t)n->rel_n && i < total; i++) if (n->rel_idx[i] != i) { ordered = false; break; }
    CHECK(ordered);
    CHECK((uint32_t)n->rel_calls_total == total);                            /* exactly once */
}

static void test_reliable_ordered_exactly_once(void)
{
    static World w; world_init(&w, 21, 1);
    w.link.loss_permille = 300; w.link.dup_permille = 150; w.link.delay_min_ms = 5; w.link.delay_max_ms = 80;
    CHECK(connect_c1(&w, 4500));
    uint32_t nc = 0, nh = 0;
    const uint32_t total = 400;
    for (int t = 0; t < 120000 && (w.host.rel_n < (int)total || w.c1.rel_n < (int)total); t += 5) {
        feed_reliable(&w, &w.c1, 0, &nc, total);
        feed_reliable(&w, &w.host, 0, &nh, total);
        step(&w, 5);
    }
    check_in_order(&w.host, total);
    check_in_order(&w.c1, total);
    run(&w, 3000);
    check_in_order(&w.host, total);                                          /* nothing late or repeated */
    check_in_order(&w.c1, total);
    NetPeerInfo pi;
    CHECK(net_peer_info(&w.c1.ep, 0, &pi) && pi.reliable_queued == 0 && pi.reliable_resent > 0);
    CHECK(w.c1.disconnected_calls == 0 && w.host.disconnected_calls == 0);
    CHECK(w.link.oversize == 0 && w.link.queue_overflow == 0);
    world_free(&w);
}

static void test_reliable_backpressure_and_big_messages(void)
{
    static World w; world_init(&w, 22, 1);
    CHECK(connect_c1(&w, 1000));
    uint8_t buf[NET_MAX_RELIABLE_MSG + 1];
    memset(buf, 0xAB, sizeof buf);
    CHECK(!net_send_reliable(&w.c1.ep, 0, buf, NET_MAX_RELIABLE_MSG + 1));
    CHECK(!net_send_reliable(&w.c1.ep, 0, buf, 0));
    CHECK(!net_send_reliable(&w.c1.ep, 0, NULL, 4));
    CHECK(!net_send_reliable(&w.c1.ep, 1, buf, 4));
    CHECK(!net_send_reliable(&w.c1.ep, -1, buf, 4));
    uint32_t next = 0;
    uint8_t m[NET_MAX_RELIABLE_MSG];
    int accepted = 0;
    for (;;) {                                                                /* fill the window with max-size messages */
        size_t len = NET_MAX_RELIABLE_MSG;
        m[0] = (uint8_t)(next >> 24); m[1] = (uint8_t)(next >> 16); m[2] = (uint8_t)(next >> 8); m[3] = (uint8_t)next;
        for (size_t i = 4; i < len; i++) m[i] = (uint8_t)(next * 31u + i);
        if (!net_send_reliable(&w.c1.ep, 0, m, len)) break;
        next++; accepted++;
    }
    CHECK(accepted == NET_REL_WINDOW);
    /* plus 400-byte unreliable messages, so the datagram size budget is exercised */
    uint8_t u[NET_MAX_UNRELIABLE_MSG];
    memset(u, 1, sizeof u);
    CHECK(net_send_unreliable(&w.c1.ep, 0, 3, u, sizeof u));
    run(&w, 6000);
    CHECK(w.host.rel_calls_total == NET_REL_WINDOW);
    CHECK(w.link.oversize == 0 && w.link.max_len <= NET_MAX_DATAGRAM);
    NetPeerInfo pi;
    CHECK(net_peer_info(&w.c1.ep, 0, &pi) && pi.reliable_queued == 0);
    CHECK(net_send_reliable(&w.c1.ep, 0, m, 10));                            /* room again */
    world_free(&w);
}

static void test_unreliable_at_most_once(void)
{
    static World w; world_init(&w, 31, 1);
    w.link.loss_permille = 200; w.link.dup_permille = 300; w.link.delay_min_ms = 5; w.link.delay_max_ms = 60;
    CHECK(connect_c1(&w, 4500));
    uint8_t buf[NET_MAX_UNRELIABLE_MSG];
    const uint32_t total = 3000;
    for (uint32_t i = 0; i < total; i++) {
        size_t len = make_msg(i, buf, sizeof buf);
        CHECK(net_send_unreliable(&w.c1.ep, 0, 7, buf, len));
        step(&w, 5);
    }
    run(&w, 1000);
    CHECK(w.host.unrel_dups == 0 && w.host.unrel_bad == 0);
    CHECK(w.host.unrel_seen_n > total * 6 / 10 && w.host.unrel_seen_n <= total);
    CHECK(!net_send_unreliable(&w.c1.ep, 0, 7, buf, NET_MAX_UNRELIABLE_MSG + 1));
    CHECK(!net_send_unreliable(&w.c1.ep, 0, 7, buf, 0));
    /* the buffer for one datagram fills up */
    int ok = 0;
    for (int i = 0; i < 100; i++) if (net_send_unreliable(&w.c1.ep, 0, 7, buf, 100)) ok++;
    CHECK(ok > 0 && ok < 100);
    world_free(&w);
}

static void test_timeout_and_disconnect(void)
{
    static World w; world_init(&w, 41, 1);
    CHECK(connect_c1(&w, 1000));
    run(&w, 1000);
    w.link.blackhole = true;
    run(&w, 3500);
    CHECK(w.host.disconnected_calls == 1 && w.host.last_reason == NET_REASON_TIMEOUT);
    CHECK(w.c1.disconnected_calls == 1 && w.c1.last_reason == NET_REASON_TIMEOUT);
    CHECK(!net_send_reliable(&w.c1.ep, 0, "x", 1) && !net_send_reliable(&w.host.ep, 0, "x", 1));
    world_free(&w);

    static World d; world_init(&d, 42, 1);
    CHECK(connect_c1(&d, 1000));
    run(&d, 500);
    net_disconnect(&d.c1.ep, 0);
    CHECK(d.c1.disconnected_calls == 1 && d.c1.last_reason == NET_REASON_LOCAL);
    run(&d, 100);
    CHECK(d.host.disconnected_calls == 1 && d.host.last_reason == NET_REASON_REMOTE);
    net_disconnect(&d.c1.ep, 0);                                              /* nothing happens twice */
    run(&d, 500);
    CHECK(d.c1.disconnected_calls == 1 && d.host.disconnected_calls == 1);
    /* the slot is free again and can be reused */
    CHECK(net_connect(&d.c1.ep, HOST_ADDR, d.link.now));
    for (int t = 0; t < 1000 && d.c1.connected_calls < 2; t += 5) step(&d, 5);
    CHECK(d.c1.connected_calls == 2 && d.host.connected_calls == 2);
    world_free(&d);

    /* a disconnect with every packet lost still ends on the other side, by timeout */
    static World e; world_init(&e, 43, 1);
    CHECK(connect_c1(&e, 1000));
    run(&e, 500);
    e.link.blackhole = true;
    net_disconnect(&e.c1.ep, 0);
    run(&e, 3500);
    CHECK(e.host.disconnected_calls == 1 && e.host.last_reason == NET_REASON_TIMEOUT);
    world_free(&e);

    /* the host disconnects a client */
    static World f; world_init(&f, 44, 1);
    CHECK(connect_c1(&f, 1000));
    run(&f, 500);
    net_disconnect(&f.host.ep, 0);
    run(&f, 100);
    CHECK(f.c1.disconnected_calls == 1 && f.c1.last_reason == NET_REASON_REMOTE);
    CHECK(f.host.last_reason == NET_REASON_LOCAL);
    world_free(&f);
}

static void test_client_restart(void)
{
    static World w; world_init(&w, 51, 1);
    CHECK(connect_c1(&w, 1000));
    run(&w, 500);
    /* the client process restarts at the same address with fresh state */
    node_setup(&w, &w.c1, 11, NET_ROLE_CLIENT, C1_ADDR, 1, APP_ID);
    CHECK(net_connect(&w.c1.ep, HOST_ADDR, w.link.now));
    for (int t = 0; t < 2000 && !w.c1.connected_calls; t += 5) step(&w, 5);
    CHECK(w.c1.connected_calls == 1);
    CHECK(w.host.disconnected_calls == 1 && w.host.last_reason == NET_REASON_REMOTE);
    CHECK(w.host.connected_calls == 2);
    uint8_t m[8]; size_t len = make_msg(0, m, sizeof m);
    CHECK(net_send_reliable(&w.c1.ep, 0, m, len));
    run(&w, 500);
    CHECK(w.host.rel_n == 1);
    world_free(&w);
}

static void test_rtt_and_idle_traffic(void)
{
    static World w; world_init(&w, 61, 1);
    w.link.delay_min_ms = 40; w.link.delay_max_ms = 40;
    CHECK(connect_c1(&w, 2000));
    unsigned sent0 = w.link.sent;
    run(&w, 10000);
    NetPeerInfo ci, hi;
    CHECK(net_peer_info(&w.c1.ep, 0, &ci) && net_peer_info(&w.host.ep, 0, &hi));
    CHECK(ci.rtt_ms >= 75 && ci.rtt_ms <= 100);
    CHECK(hi.rtt_ms >= 75 && hi.rtt_ms <= 100);
    CHECK(w.link.sent - sent0 < 120);                                         /* ~4 per second per side when idle */
    CHECK(ci.datagrams_acked > 0 && ci.datagrams_acked <= ci.datagrams_sent);
    world_free(&w);
}

static void test_replay_and_wrong_source(void)
{
    static World w; world_init(&w, 71, 1);
    CHECK(connect_c1(&w, 1000));
    run(&w, 500);
    /* a reliable message and an unreliable one, captured as they are sent */
    uint8_t m[16]; size_t len = make_msg(0, m, sizeof m);
    int rec0 = w.link.record_count;
    CHECK(net_send_reliable(&w.c1.ep, 0, m, len));
    uint8_t u[64]; size_t ulen = make_msg(5, u, sizeof u);
    CHECK(net_send_unreliable(&w.c1.ep, 0, 7, u, ulen));
    run(&w, 300);
    CHECK(w.host.rel_n == 1 && w.host.unrel_seen_n == 1);
    int replays = 0;
    for (int i = rec0; i < w.link.record_count; i++) {
        SimRecord* r = &w.link.record[i];
        if (r->from.ip != C1_ADDR.ip || r->len <= NET_HEADER_SIZE + 2) continue;
        for (int k = 0; k < 5; k++) net_receive(&w.host.ep, &r->from, r->data, r->len, w.link.now);
        replays++;
    }
    CHECK(replays >= 1);
    CHECK(w.host.rel_n == 1 && w.host.rel_calls_total == 1 && w.host.unrel_seen_n == 1 && w.host.unrel_dups == 0);

    /* an unseen datagram (the link drops it) is rejected from the wrong address or session, accepted once from the right one */
    w.link.blackhole = true;
    uint8_t m2[16]; size_t len2 = make_msg(1, m2, sizeof m2);
    int rec1 = w.link.record_count;
    CHECK(net_send_reliable(&w.c1.ep, 0, m2, len2));
    run(&w, 300);
    w.link.blackhole = false;
    SimRecord* fresh = NULL;
    for (int i = rec1; i < w.link.record_count; i++) {
        SimRecord* r = &w.link.record[i];
        if (r->from.ip == C1_ADDR.ip && r->len > NET_HEADER_SIZE + 2 && r->data[NET_HEADER_SIZE] > 0) { fresh = r; break; }
    }
    CHECK(fresh != NULL);
    if (fresh) {
        NetAddr wrong = { C1_ADDR.ip, 5999 };
        net_receive(&w.host.ep, &wrong, fresh->data, fresh->len, w.link.now);
        net_receive(&w.host.ep, &C2_ADDR, fresh->data, fresh->len, w.link.now);
        CHECK(w.host.rel_n == 1);
        uint8_t bad[NET_MAX_DATAGRAM];
        memcpy(bad, fresh->data, fresh->len);
        bad[4] ^= 0x01;                                                       /* wrong session id */
        net_receive(&w.host.ep, &C1_ADDR, bad, fresh->len, w.link.now);
        CHECK(w.host.rel_n == 1);
        net_receive(&w.host.ep, &C1_ADDR, fresh->data, fresh->len, w.link.now);
        CHECK(w.host.rel_n == 2);
        net_receive(&w.host.ep, &C1_ADDR, fresh->data, fresh->len, w.link.now);
        CHECK(w.host.rel_n == 2);
    }
    world_free(&w);
}

static void test_sequence_wraparound(void)
{
    static World w; world_init(&w, 81, 1);
    w.wrap_base = 65500;
    w.link.loss_permille = 50; w.link.dup_permille = 50; w.link.delay_min_ms = 2; w.link.delay_max_ms = 20;
    CHECK(connect_c1(&w, 4500));
    uint32_t nc = 0, nh = 0;
    const uint32_t total = 3000;
    for (int t = 0; t < 600000 && (w.host.rel_n < (int)total || w.c1.rel_n < (int)total); t += 2) {
        feed_reliable(&w, &w.c1, 0, &nc, total);
        feed_reliable(&w, &w.host, 0, &nh, total);
        step(&w, 2);
    }
    check_in_order(&w.host, total);
    check_in_order(&w.c1, total);
    /* both the event numbers and the datagram numbers went past 65535 */
    CHECK(w.c1.ep.peers[0].rel_next_seq < 4000 && w.host.ep.peers[0].rel_next_seq < 4000);
    CHECK(w.c1.disconnected_calls == 0 && w.host.disconnected_calls == 0);
    world_free(&w);
}

static void fuzz_one(World* w, uint32_t seed_val, int rounds)
{
    uint32_t s = seed_val;
    uint8_t buf[NET_MAX_DATAGRAM + 40];
    for (int r = 0; r < rounds; r++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        size_t n = s % (NET_MAX_DATAGRAM + 40);
        for (size_t i = 0; i < n; i++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; buf[i] = (uint8_t)s; }
        if (n >= 4 && (s & 3) != 0) { buf[0] = 'M'; buf[1] = 'N'; buf[2] = NET_PROTOCOL_VERSION; buf[3] = (uint8_t)(1 + s % 7); }
        NetAddr from = (s & 8) ? C1_ADDR : C2_ADDR;
        net_receive(&w->host.ep, &from, buf, n, w->link.now);
        net_receive(&w->c1.ep, &HOST_ADDR, buf, n, w->link.now);
    }
}

static void test_fuzz(void)
{
    /* random garbage and almost-valid headers, in every connection state: nothing crashes and no payload is delivered */
    static World w; world_init(&w, 91, 1);
    fuzz_one(&w, 12345, 100000);                                             /* idle */
    CHECK(w.host.connected_calls == 0 && w.c1.connected_calls == 0 && w.host.rel_calls_total == 0);
    CHECK(net_connect(&w.c1.ep, HOST_ADDR, w.link.now));
    fuzz_one(&w, 777, 50000);                                                /* while connecting */
    for (int t = 0; t < 2000 && !(w.c1.connected_calls && w.host.connected_calls); t += 5) step(&w, 5);
    CHECK(w.c1.connected_calls >= 1);
    fuzz_one(&w, 4242, 100000);                                              /* connected */
    CHECK(w.host.rel_calls_total == 0 && w.c1.rel_calls_total == 0);
    /* mutate real captured traffic */
    uint8_t m[40]; size_t len = make_msg(3, m, sizeof m);
    CHECK(net_send_reliable(&w.c1.ep, 0, m, len));
    run(&w, 500);
    uint32_t s = 99;
    for (int r = 0; r < 20000 && w.link.record_count > 0; r++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        SimRecord* rec = &w.link.record[s % (uint32_t)w.link.record_count];
        uint8_t buf[NET_MAX_DATAGRAM + 8];
        memcpy(buf, rec->data, rec->len);
        size_t n = rec->len;
        int flips = 1 + (int)(s % 4);
        for (int k = 0; k < flips; k++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; buf[s % n] ^= (uint8_t)(1u << (s % 8)); }
        if (s & 16) n = s % (n + 1);
        net_receive(&w.host.ep, &rec->from, buf, n, w.link.now);
        net_receive(&w.c1.ep, &rec->from, buf, n, w.link.now);
    }
    CHECK(w.link.oversize == 0);
    world_free(&w);
}

int main(void)
{
    test_seq_helper();
    test_bad_config();
    test_handshake_clean();
    test_handshake_lossy();
    test_handshake_blackhole();
    test_reject_full_and_version();
    test_handshake_spoofing();
    test_pending_eviction();
    test_reliable_ordered_exactly_once();
    test_reliable_backpressure_and_big_messages();
    test_unreliable_at_most_once();
    test_timeout_and_disconnect();
    test_client_restart();
    test_rtt_and_idle_traffic();
    test_replay_and_wrong_source();
    test_sequence_wraparound();
    test_fuzz();
    printf(failures ? "net_session: %d FAILED\n" : "net_session: all passed\n", failures);
    return failures != 0;
}
