#include "net/session.h"
#include <string.h>

enum { T_HELLO = 1, T_CHALLENGE, T_CONNECT, T_ACCEPT, T_REJECT, T_DATA, T_DISCONNECT };
#define HANDSHAKE_RETRY_MS   250
#define PENDING_EXPIRE_MS    5000
#define MIN_RESEND_MS        40
#define MAX_RESEND_MS        1000
#define DEFAULT_RESEND_MS    200
#define MAX_UNREL_PER_DATAGRAM 32

/* ------------------------------------------------------------------ wire helpers (big-endian) */
static void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint16_t rd16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

bool net_seq_newer(uint16_t a, uint16_t b) { return (int16_t)(uint16_t)(a - b) > 0; }

typedef struct { uint8_t type; uint32_t session, ack_bits; uint16_t seq, ack, rel_ack, ack_delay; } Hdr;

static bool parse_hdr(const uint8_t* d, size_t n, Hdr* h)
{
    if (n < NET_HEADER_SIZE || n > NET_MAX_DATAGRAM) return false;
    if (d[0] != 'M' || d[1] != 'N' || d[2] != NET_PROTOCOL_VERSION) return false;
    if (d[3] < T_HELLO || d[3] > T_DISCONNECT) return false;
    h->type = d[3];
    h->session = rd32(d + 4);
    h->seq = rd16(d + 8);
    h->ack = rd16(d + 10);
    h->ack_bits = rd32(d + 12);
    h->rel_ack = rd16(d + 16);
    h->ack_delay = rd16(d + 18);
    return true;
}

static void put_hdr(uint8_t* b, uint8_t type, uint32_t session, uint16_t seq, uint16_t ack, uint32_t ack_bits, uint16_t rel_ack, uint16_t ack_delay)
{
    b[0] = 'M'; b[1] = 'N'; b[2] = NET_PROTOCOL_VERSION; b[3] = type;
    wr32(b + 4, session); wr16(b + 8, seq); wr16(b + 10, ack); wr32(b + 12, ack_bits); wr16(b + 16, rel_ack); wr16(b + 18, ack_delay);
}

static bool addr_eq(const NetAddr* a, const NetAddr* b) { return a->ip == b->ip && a->port == b->port; }

/* ------------------------------------------------------------------ setup */
bool net_init(NetEndpoint* ep, const NetConfig* cfg, const NetCallbacks* cb, void* user)
{
    if (!cfg || !cb || !cfg->send || !cfg->rand32) return false;
    if (cfg->timeout_ms == 0 || cfg->connect_timeout_ms == 0 || cfg->keepalive_ms == 0) return false;
    if (cfg->role == NET_ROLE_HOST && (cfg->max_peers < 1 || cfg->max_peers > NET_MAX_PEERS)) return false;
    memset(ep, 0, sizeof *ep);
    ep->cfg = *cfg;
    if (cfg->role == NET_ROLE_CLIENT) ep->cfg.max_peers = 1;
    ep->cb = *cb;
    ep->user = user;
    ep->client_state = NET_STATE_IDLE;
    ep->client_slot = -1;
    return true;
}

static void send_raw(NetEndpoint* ep, const NetAddr* to, const uint8_t* d, size_t n)
{
    ep->cfg.send(ep->cfg.io_user, to, d, n);
}

static uint32_t rand_nonzero(NetEndpoint* ep)
{
    uint32_t v = ep->cfg.rand32(ep->cfg.rand_user);
    return v ? v : 1u;
}

static void peer_reset(NetPeer* p, const NetAddr* addr, uint32_t session, uint64_t now)
{
    memset(p, 0, sizeof *p);
    p->active = true;
    p->addr = *addr;
    p->session = session;
    p->last_recv_ms = now;
    p->send_seq = 0;                 /* first datagram is 1 */
    p->rel_next_seq = 1;
    p->rel_expected = 1;
    p->force_send = true;
}

/* ------------------------------------------------------------------ handshake sends */
static void send_hello(NetEndpoint* ep)
{
    uint8_t b[NET_HEADER_SIZE + 8];
    put_hdr(b, T_HELLO, 0, 0, 0, 0, 0, 0);
    wr32(b + NET_HEADER_SIZE, ep->nonce); wr32(b + NET_HEADER_SIZE + 4, ep->cfg.app_id);
    send_raw(ep, &ep->host_addr, b, sizeof b);
}
static void send_connect(NetEndpoint* ep)
{
    uint8_t b[NET_HEADER_SIZE + 8];
    put_hdr(b, T_CONNECT, 0, 0, 0, 0, 0, 0);
    wr32(b + NET_HEADER_SIZE, ep->nonce); wr32(b + NET_HEADER_SIZE + 4, ep->cookie);
    send_raw(ep, &ep->host_addr, b, sizeof b);
}
static void send_challenge(NetEndpoint* ep, const NetAddr* to, uint32_t nonce, uint32_t cookie)
{
    uint8_t b[NET_HEADER_SIZE + 8];
    put_hdr(b, T_CHALLENGE, 0, 0, 0, 0, 0, 0);
    wr32(b + NET_HEADER_SIZE, nonce); wr32(b + NET_HEADER_SIZE + 4, cookie);
    send_raw(ep, to, b, sizeof b);
}
static void send_accept(NetEndpoint* ep, const NetPeer* p, int slot)
{
    uint8_t b[NET_HEADER_SIZE + 9];
    put_hdr(b, T_ACCEPT, 0, 0, 0, 0, 0, 0);
    wr32(b + NET_HEADER_SIZE, p->nonce); wr32(b + NET_HEADER_SIZE + 4, p->session); b[NET_HEADER_SIZE + 8] = (uint8_t)slot;
    send_raw(ep, &p->addr, b, sizeof b);
}
static void send_reject(NetEndpoint* ep, const NetAddr* to, uint32_t nonce, NetReason why)
{
    uint8_t b[NET_HEADER_SIZE + 5];
    put_hdr(b, T_REJECT, 0, 0, 0, 0, 0, 0);
    b[NET_HEADER_SIZE] = (uint8_t)why; wr32(b + NET_HEADER_SIZE + 1, nonce);
    send_raw(ep, to, b, sizeof b);
}

/* ------------------------------------------------------------------ peer lifecycle */
static void close_peer(NetEndpoint* ep, int idx, NetReason why)
{
    NetPeer* p = &ep->peers[idx];
    if (!p->active) return;
    p->active = false;
    if (ep->cfg.role == NET_ROLE_CLIENT) ep->client_state = NET_STATE_CLOSED;
    if (ep->cb.on_disconnected) ep->cb.on_disconnected(ep->user, idx, why);
}

static int find_peer_by_addr(NetEndpoint* ep, const NetAddr* a)
{
    for (int i = 0; i < ep->cfg.max_peers; i++)
        if (ep->peers[i].active && addr_eq(&ep->peers[i].addr, a)) return i;
    return -1;
}

bool net_connect(NetEndpoint* ep, NetAddr host, uint64_t now_ms)
{
    if (ep->cfg.role != NET_ROLE_CLIENT) return false;
    if (ep->client_state == NET_STATE_CONNECTING || ep->client_state == NET_STATE_CONNECTED) return false;
    ep->host_addr = host;
    ep->nonce = rand_nonzero(ep);
    ep->cookie = 0;
    ep->have_cookie = false;
    ep->connect_start_ms = now_ms;
    ep->last_handshake_ms = now_ms;
    ep->client_slot = -1;
    ep->client_state = NET_STATE_CONNECTING;
    send_hello(ep);
    return true;
}

/* ------------------------------------------------------------------ datagram bookkeeping */
/* Returns true if this datagram sequence number is new (and records it). */
static bool note_received_seq(NetPeer* p, uint16_t seq, uint64_t now)
{
    if (!p->have_recv) { p->have_recv = true; p->recv_latest = seq; p->recv_bits = 0; p->recv_latest_ms = now; return true; }
    int16_t d = (int16_t)(uint16_t)(seq - p->recv_latest);
    if (d == 0) return false;
    if (d > 0) {
        uint32_t shifted = d < 32 ? (p->recv_bits << d) : 0;
        p->recv_bits = d <= 32 ? (shifted | (1u << (d - 1))) : 0;
        p->recv_latest = seq;
        p->recv_latest_ms = now;
        return true;
    }
    int age = -(int)d;                              /* 1..32768 */
    if (age > 32) return false;                     /* too old to tell: drop */
    uint32_t bit = 1u << (age - 1);
    if (p->recv_bits & bit) return false;
    p->recv_bits |= bit;
    return true;
}

static void rtt_sample(NetPeer* p, uint32_t sample)
{
    if (!p->have_rtt) { p->srtt_ms = sample; p->rttvar_ms = sample / 2; p->have_rtt = true; return; }
    uint32_t diff = sample > p->srtt_ms ? sample - p->srtt_ms : p->srtt_ms - sample;
    p->rttvar_ms = (3 * p->rttvar_ms + diff) / 4;
    p->srtt_ms = (7 * p->srtt_ms + sample) / 8;
}

static void mark_acked(NetPeer* p, uint16_t seq, uint64_t now, bool sample, uint32_t ack_delay)
{
    int i = seq & 63;
    if (!p->ring[i].valid || p->ring[i].seq != seq || p->ring[i].acked) return;
    p->ring[i].acked = 1;
    p->n_acked++;
    if (sample && now >= p->ring[i].sent_ms) {
        uint32_t elapsed = (uint32_t)(now - p->ring[i].sent_ms);
        rtt_sample(p, elapsed > ack_delay ? elapsed - ack_delay : 0);      /* minus the time the peer sat on the ack */
    }
}

static void process_acks(NetPeer* p, const Hdr* h, uint64_t now)
{
    mark_acked(p, h->ack, now, true, h->ack_delay);
    for (int i = 0; i < 32; i++)
        if (h->ack_bits & (1u << i)) mark_acked(p, (uint16_t)(h->ack - 1 - i), now, false, 0);

    /* cumulative reliable ack: drop every queued message with seq <= rel_ack, but never accept an ack for
     * something we have not sent (rel_ack must lie within [first - 1, next_seq - 1]) */
    if (p->rel_count == 0) return;
    uint16_t first_seq = p->rel[p->rel_first].seq;
    uint16_t last_sent = (uint16_t)(p->rel_next_seq - 1);
    if (net_seq_newer(h->rel_ack, last_sent)) return;                         /* ahead of what we sent */
    while (p->rel_count > 0) {
        uint16_t s = p->rel[p->rel_first].seq;
        if (net_seq_newer(s, h->rel_ack)) break;
        p->rel_first = (p->rel_first + 1) % NET_REL_WINDOW;
        p->rel_count--;
    }
    (void)first_seq;
}

static uint32_t resend_interval(const NetPeer* p)
{
    if (!p->have_rtt) return DEFAULT_RESEND_MS;
    uint32_t v = p->srtt_ms + 2 * p->rttvar_ms + 20;
    return v < MIN_RESEND_MS ? MIN_RESEND_MS : (v > MAX_RESEND_MS ? MAX_RESEND_MS : v);
}

/* ------------------------------------------------------------------ DATA datagrams */
/* Validates the whole payload before anything is delivered. */
static bool validate_data(const uint8_t* d, size_t n, int* n_rel, int* n_un)
{
    if (n < NET_HEADER_SIZE + 2) return false;
    const uint8_t* p = d + NET_HEADER_SIZE;
    const uint8_t* end = d + n;
    int nr = p[0], nu = p[1];
    p += 2;
    if (nr > NET_REL_WINDOW || nu > MAX_UNREL_PER_DATAGRAM) return false;
    for (int i = 0; i < nr; i++) {
        if (end - p < 4) return false;
        uint16_t len = rd16(p + 2);
        if (len == 0 || len > NET_MAX_RELIABLE_MSG || (size_t)(end - p) < 4u + len) return false;
        p += 4 + len;
    }
    for (int i = 0; i < nu; i++) {
        if (end - p < 3) return false;
        uint16_t len = rd16(p + 1);
        if (len == 0 || len > NET_MAX_UNRELIABLE_MSG || (size_t)(end - p) < 3u + len) return false;
        p += 3 + len;
    }
    if (p != end) return false;
    *n_rel = nr; *n_un = nu;
    return true;
}

static void handle_data(NetEndpoint* ep, int idx, const Hdr* h, const uint8_t* d, size_t n, uint64_t now)
{
    NetPeer* p = &ep->peers[idx];
    int nr, nu;
    if (!validate_data(d, n, &nr, &nu)) return;
    if (!note_received_seq(p, h->seq, now)) return;               /* duplicate, replay or too old */
    p->n_recv++;
    p->last_recv_ms = now;
    p->confirmed = true;
    process_acks(p, h, now);

    uint32_t session = p->session;
    const uint8_t* q = d + NET_HEADER_SIZE + 2;
    bool got_rel = false;
    for (int i = 0; i < nr; i++) {
        uint16_t seq = rd16(q), len = rd16(q + 2);
        const uint8_t* body = q + 4;
        q += 4 + len;
        if (seq != p->rel_expected) continue;                /* duplicate or ahead: the sender repeats it */
        p->rel_expected++;
        got_rel = true;
        if (ep->cb.on_reliable) ep->cb.on_reliable(ep->user, idx, body, len);
        if (!p->active || p->session != session) return;     /* a callback disconnected */
    }
    for (int i = 0; i < nu; i++) {
        uint8_t ch = q[0];
        uint16_t len = rd16(q + 1);
        const uint8_t* body = q + 3;
        q += 3 + len;
        if (ep->cb.on_unreliable) ep->cb.on_unreliable(ep->user, idx, ch, body, len);
        if (!p->active || p->session != session) return;
    }
    if (got_rel) p->force_send = true;                       /* ack soon */
}

static bool reliable_due(const NetPeer* p, uint64_t now)
{
    uint32_t rto = resend_interval(p);
    for (int i = 0; i < p->rel_count; i++) {
        const NetRelMsg* m = &p->rel[(p->rel_first + i) % NET_REL_WINDOW];
        if (!m->sent || now - m->last_sent_ms >= rto) return true;
    }
    return false;
}

static void send_data(NetEndpoint* ep, int idx, uint64_t now)
{
    NetPeer* p = &ep->peers[idx];
    uint8_t buf[NET_MAX_DATAGRAM];
    uint8_t* w = buf + NET_HEADER_SIZE + 2;
    uint8_t* limit = buf + NET_MAX_DATAGRAM;

    int nr = 0;
    if (p->rel_count > 0 && reliable_due(p, now)) {
        size_t unrel_room = (size_t)p->unrel_len;
        for (int i = 0; i < p->rel_count; i++) {             /* oldest first: the receiver needs the prefix */
            NetRelMsg* m = &p->rel[(p->rel_first + i) % NET_REL_WINDOW];
            if ((size_t)(limit - w) < 4u + m->len + unrel_room) break;
            wr16(w, m->seq); wr16(w + 2, m->len);
            memcpy(w + 4, m->data, m->len);
            w += 4 + m->len;
            if (m->sent) p->n_resent++;
            m->sent = 1;
            m->last_sent_ms = now;
            nr++;
        }
    }
    int nu = 0;
    if (p->unrel_len > 0 && (size_t)(limit - w) >= (size_t)p->unrel_len) {
        memcpy(w, p->unrel, (size_t)p->unrel_len);
        w += p->unrel_len;
        nu = p->unrel_count;
    }
    p->unrel_len = 0;
    p->unrel_count = 0;

    p->send_seq++;
    uint64_t held = p->have_recv && now > p->recv_latest_ms ? now - p->recv_latest_ms : 0;
    put_hdr(buf, T_DATA, p->session, p->send_seq, p->have_recv ? p->recv_latest : 0,
            p->have_recv ? p->recv_bits : 0, (uint16_t)(p->rel_expected - 1), (uint16_t)(held > 65535 ? 65535 : held));
    buf[NET_HEADER_SIZE] = (uint8_t)nr;
    buf[NET_HEADER_SIZE + 1] = (uint8_t)nu;
    int ri = p->send_seq & 63;
    p->ring[ri].seq = p->send_seq; p->ring[ri].valid = 1; p->ring[ri].acked = 0; p->ring[ri].sent_ms = now;
    p->n_sent++;
    p->last_send_ms = now;
    p->force_send = false;
    send_raw(ep, &p->addr, buf, (size_t)(w - buf));
}

/* ------------------------------------------------------------------ receive */
static void host_on_hello(NetEndpoint* ep, const NetAddr* from, const uint8_t* pl, uint64_t now)
{
    uint32_t nonce = rd32(pl), app_id = rd32(pl + 4);
    if (app_id != ep->cfg.app_id) { send_reject(ep, from, nonce, NET_REASON_REJECTED_VERSION); return; }
    int idx = find_peer_by_addr(ep, from);
    if (idx >= 0) {
        if (ep->peers[idx].nonce == nonce) return;           /* a repeat of the handshake we already completed */
        close_peer(ep, idx, NET_REASON_REMOTE);              /* the client restarted: drop the old connection */
    }
    bool free_slot = false;
    for (int i = 0; i < ep->cfg.max_peers; i++) if (!ep->peers[i].active) free_slot = true;
    if (!free_slot) { send_reject(ep, from, nonce, NET_REASON_REJECTED_FULL); return; }

    NetPending* slot = NULL;
    for (int i = 0; i < NET_PENDING_MAX; i++) {              /* reuse this address's entry, else a free or the oldest */
        NetPending* c = &ep->pending[i];
        if (c->used && addr_eq(&c->addr, from)) { slot = c; break; }
    }
    if (!slot) {
        for (int i = 0; i < NET_PENDING_MAX; i++) {
            NetPending* c = &ep->pending[i];
            if (!c->used || now - c->created_ms > PENDING_EXPIRE_MS) { slot = c; break; }
        }
    }
    if (!slot) {
        slot = &ep->pending[0];
        for (int i = 1; i < NET_PENDING_MAX; i++) if (ep->pending[i].created_ms < slot->created_ms) slot = &ep->pending[i];
    }
    if (!(slot->used && addr_eq(&slot->addr, from) && slot->nonce == nonce)) {
        slot->used = true; slot->addr = *from; slot->nonce = nonce; slot->cookie = rand_nonzero(ep);
        slot->created_ms = now;
    }
    send_challenge(ep, from, nonce, slot->cookie);
}

static void host_on_connect(NetEndpoint* ep, const NetAddr* from, const uint8_t* pl, uint64_t now)
{
    uint32_t nonce = rd32(pl), cookie = rd32(pl + 4);
    int idx = find_peer_by_addr(ep, from);
    if (idx >= 0) {                                          /* retransmitted CONNECT: repeat the ACCEPT */
        NetPeer* p = &ep->peers[idx];
        if (p->nonce == nonce && p->cookie == cookie) send_accept(ep, p, idx);
        return;
    }
    NetPending* pend = NULL;
    for (int i = 0; i < NET_PENDING_MAX; i++) {
        NetPending* c = &ep->pending[i];
        if (c->used && addr_eq(&c->addr, from) && c->nonce == nonce && c->cookie == cookie &&
            now - c->created_ms <= PENDING_EXPIRE_MS) { pend = c; break; }
    }
    if (!pend) return;                                       /* unknown cookie: ignore (no reply to spoofers) */
    int slot = -1;
    for (int i = 0; i < ep->cfg.max_peers; i++) if (!ep->peers[i].active) { slot = i; break; }
    if (slot < 0) { send_reject(ep, from, nonce, NET_REASON_REJECTED_FULL); pend->used = false; return; }
    NetPeer* p = &ep->peers[slot];
    peer_reset(p, from, rand_nonzero(ep), now);
    p->nonce = nonce;
    p->cookie = cookie;
    pend->used = false;
    send_accept(ep, p, slot);
    if (ep->cb.on_connected) ep->cb.on_connected(ep->user, slot);
}

static void client_on_handshake(NetEndpoint* ep, const Hdr* h, const NetAddr* from, const uint8_t* pl, size_t plen, uint64_t now)
{
    if (ep->client_state != NET_STATE_CONNECTING || !addr_eq(from, &ep->host_addr)) return;
    if (h->type == T_CHALLENGE && plen == 8) {
        if (rd32(pl) != ep->nonce) return;
        ep->cookie = rd32(pl + 4);
        ep->have_cookie = true;
        ep->last_handshake_ms = now;
        send_connect(ep);
    } else if (h->type == T_ACCEPT && plen == 9) {
        if (rd32(pl) != ep->nonce || !ep->have_cookie) return;
        uint32_t session = rd32(pl + 4);
        if (session == 0 || pl[8] >= NET_MAX_PEERS) return;
        ep->client_slot = (int8_t)pl[8];
        peer_reset(&ep->peers[0], from, session, now);
        ep->peers[0].nonce = ep->nonce;
        ep->peers[0].cookie = ep->cookie;
        ep->client_state = NET_STATE_CONNECTED;
        if (ep->cb.on_connected) ep->cb.on_connected(ep->user, 0);
    } else if (h->type == T_REJECT && plen == 5) {
        if (rd32(pl + 1) != ep->nonce) return;
        NetReason why = pl[0] == NET_REASON_REJECTED_FULL ? NET_REASON_REJECTED_FULL : NET_REASON_REJECTED_VERSION;
        ep->client_state = NET_STATE_CLOSED;
        if (ep->cb.on_disconnected) ep->cb.on_disconnected(ep->user, 0, why);
    }
}

void net_receive(NetEndpoint* ep, const NetAddr* from, const uint8_t* data, size_t n, uint64_t now_ms)
{
    Hdr h;
    if (!parse_hdr(data, n, &h)) return;
    const uint8_t* pl = data + NET_HEADER_SIZE;
    size_t plen = n - NET_HEADER_SIZE;

    if (ep->cfg.role == NET_ROLE_HOST) {
        switch (h.type) {
        case T_HELLO:   if (plen == 8) host_on_hello(ep, from, pl, now_ms); break;
        case T_CONNECT: if (plen == 8) host_on_connect(ep, from, pl, now_ms); break;
        case T_DATA: case T_DISCONNECT: {
            int idx = find_peer_by_addr(ep, from);
            if (idx < 0 || ep->peers[idx].session != h.session) break;
            if (h.type == T_DISCONNECT) { if (plen == 0) close_peer(ep, idx, NET_REASON_REMOTE); }
            else handle_data(ep, idx, &h, data, n, now_ms);
            break;
        }
        default: break;
        }
        return;
    }
    /* client */
    switch (h.type) {
    case T_CHALLENGE: case T_ACCEPT: case T_REJECT: client_on_handshake(ep, &h, from, pl, plen, now_ms); break;
    case T_DATA: case T_DISCONNECT: {
        NetPeer* p = &ep->peers[0];
        if (ep->client_state != NET_STATE_CONNECTED || !p->active) break;
        if (!addr_eq(from, &p->addr) || p->session != h.session) break;
        if (h.type == T_DISCONNECT) { if (plen == 0) close_peer(ep, 0, NET_REASON_REMOTE); }
        else handle_data(ep, 0, &h, data, n, now_ms);
        break;
    }
    default: break;
    }
}

/* ------------------------------------------------------------------ update */
void net_update(NetEndpoint* ep, uint64_t now)
{
    if (ep->cfg.role == NET_ROLE_CLIENT && ep->client_state == NET_STATE_CONNECTING) {
        if (now - ep->connect_start_ms >= ep->cfg.connect_timeout_ms) {
            ep->client_state = NET_STATE_CLOSED;
            if (ep->cb.on_disconnected) ep->cb.on_disconnected(ep->user, 0, NET_REASON_TIMEOUT);
        } else if (now - ep->last_handshake_ms >= HANDSHAKE_RETRY_MS) {
            ep->last_handshake_ms = now;
            if (ep->have_cookie) send_connect(ep); else send_hello(ep);
        }
        return;
    }
    for (int i = 0; i < ep->cfg.max_peers; i++) {
        NetPeer* p = &ep->peers[i];
        if (!p->active) continue;
        if (now - p->last_recv_ms >= ep->cfg.timeout_ms) { close_peer(ep, i, NET_REASON_TIMEOUT); continue; }
        if (ep->cfg.role == NET_ROLE_HOST && !p->confirmed) continue;   /* wait for the client's first datagram */
        bool due = p->force_send || p->unrel_len > 0 || reliable_due(p, now) ||
                   now - p->last_send_ms >= ep->cfg.keepalive_ms;
        if (due) send_data(ep, i, now);
    }
}

/* ------------------------------------------------------------------ app API */
static NetPeer* usable_peer(NetEndpoint* ep, int peer)
{
    if (peer < 0 || peer >= ep->cfg.max_peers) return NULL;
    NetPeer* p = &ep->peers[peer];
    return p->active ? p : NULL;
}

bool net_send_reliable(NetEndpoint* ep, int peer, const void* data, size_t n)
{
    NetPeer* p = usable_peer(ep, peer);
    if (!p || !data || n == 0 || n > NET_MAX_RELIABLE_MSG || p->rel_count >= NET_REL_WINDOW) return false;
    int at = (p->rel_first + p->rel_count) % NET_REL_WINDOW;
    p->rel[at].seq = p->rel_next_seq++;
    p->rel[at].len = (uint16_t)n;
    p->rel[at].sent = 0;
    p->rel[at].last_sent_ms = 0;
    memcpy(p->rel[at].data, data, n);
    p->rel_count++;
    return true;
}

bool net_send_unreliable(NetEndpoint* ep, int peer, uint8_t channel, const void* data, size_t n)
{
    NetPeer* p = usable_peer(ep, peer);
    if (!p || !data || n == 0 || n > NET_MAX_UNRELIABLE_MSG) return false;
    if (p->unrel_count >= MAX_UNREL_PER_DATAGRAM || p->unrel_len + 3 + (int)n > NET_UNREL_BUF) return false;
    uint8_t* w = p->unrel + p->unrel_len;
    w[0] = channel; wr16(w + 1, (uint16_t)n);
    memcpy(w + 3, data, n);
    p->unrel_len += 3 + (int)n;
    p->unrel_count++;
    return true;
}

void net_disconnect(NetEndpoint* ep, int peer)
{
    NetPeer* p = usable_peer(ep, peer);
    if (!p) return;
    uint8_t b[NET_HEADER_SIZE];
    put_hdr(b, T_DISCONNECT, p->session, 0, 0, 0, 0, 0);
    for (int i = 0; i < 3; i++) send_raw(ep, &p->addr, b, sizeof b);
    close_peer(ep, peer, NET_REASON_LOCAL);
}

bool net_peer_info(const NetEndpoint* ep, int peer, NetPeerInfo* out)
{
    if (peer < 0 || peer >= ep->cfg.max_peers) return false;
    const NetPeer* p = &ep->peers[peer];
    memset(out, 0, sizeof *out);
    if (ep->cfg.role == NET_ROLE_CLIENT)
        out->state = ep->client_state;
    else
        out->state = p->active ? NET_STATE_CONNECTED : NET_STATE_IDLE;
    out->rtt_ms = p->srtt_ms;
    out->datagrams_sent = p->n_sent;
    out->datagrams_received = p->n_recv;
    out->datagrams_acked = p->n_acked;
    out->reliable_resent = p->n_resent;
    out->reliable_queued = p->rel_count;
    return true;
}

int net_client_slot(const NetEndpoint* ep)
{
    if (ep->cfg.role != NET_ROLE_CLIENT || ep->client_state != NET_STATE_CONNECTED) return -1;
    return ep->client_slot;
}
