#ifndef NET_SESSION_H
#define NET_SESSION_H

/* Connection layer for netplay (see docs/NETPLAY_DESIGN.md, sections 4 and 7, milestone 1).
 *
 * Transport-agnostic: the layer never touches a socket. The caller feeds it received datagrams with
 * net_receive(), calls net_update() every frame, and supplies a send callback. That makes it testable
 * against a simulated bad network (tests/simlink.c) and usable over plat_netio on both backends.
 *
 * What it provides, per connected peer:
 *   - a handshake (HELLO / CHALLENGE / CONNECT / ACCEPT, or REJECT) with a host-chosen cookie
 *   - datagram sequence numbers with an ack and a 32-bit ack bitfield; duplicate, replayed and too-old
 *     datagrams are dropped; round-trip time is measured from the acks
 *   - a RELIABLE channel: ordered, exactly once, resent until acknowledged (window of 32 messages)
 *   - an UNRELIABLE channel: each message is delivered at most once, possibly never
 *   - keep-alives, timeouts and an explicit disconnect
 * All multi-byte fields on the wire are big-endian. Max datagram: NET_MAX_DATAGRAM bytes.
 *
 * NOT SECURE YET. The cookie and session id travel in the clear, so anyone who can read or inject packets
 * on the path can hijack a session. Milestone 3 (encryption) replaces them with a key exchange. Do not
 * expose this to the internet until then.
 *
 * Peers: a client has one peer, index 0 (the host). A host has up to NET_MAX_PEERS, index i = player slot
 * i + 1. Callbacks run inside net_receive()/net_update(); from a callback you may call net_send_*() and
 * net_disconnect(), but not net_receive()/net_update()/net_init().
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define NET_PROTOCOL_VERSION    1
#define NET_MAX_PEERS           3
#define NET_MAX_DATAGRAM        1200
#define NET_HEADER_SIZE         20
#define NET_REL_WINDOW          32      /* reliable messages in flight per peer */
#define NET_MAX_RELIABLE_MSG    256
#define NET_UNREL_BUF           512     /* queued unreliable bytes per peer, per datagram */
#define NET_MAX_UNRELIABLE_MSG  400
#define NET_PENDING_MAX         8       /* host: half-open handshakes remembered */

typedef struct { uint32_t ip; uint16_t port; } NetAddr;   /* IPv4, host byte order */

typedef enum { NET_ROLE_CLIENT, NET_ROLE_HOST } NetRole;
typedef enum { NET_STATE_IDLE, NET_STATE_CONNECTING, NET_STATE_CONNECTED, NET_STATE_CLOSED } NetState;

typedef enum {
    NET_REASON_NONE = 0,
    NET_REASON_TIMEOUT,          /* nothing heard for timeout_ms, or the connect attempt timed out */
    NET_REASON_REMOTE,           /* the other side disconnected */
    NET_REASON_LOCAL,            /* net_disconnect() */
    NET_REASON_REJECTED_FULL,    /* host has no free slot */
    NET_REASON_REJECTED_VERSION  /* host runs a different app_id or protocol */
} NetReason;

typedef void (*NetSendFn)(void* io_user, const NetAddr* to, const uint8_t* data, size_t n);

typedef struct {
    NetRole   role;
    int       max_peers;          /* host: 1..NET_MAX_PEERS (2-player game = 1). client: ignored (1) */
    uint32_t  app_id;             /* build/protocol identity; host rejects clients with another value */
    uint32_t  timeout_ms;         /* no valid datagram for this long => disconnect */
    uint32_t  connect_timeout_ms; /* client: give up connecting after this long */
    uint32_t  keepalive_ms;       /* send something at least this often */
    NetSendFn send;
    void*     io_user;
    /* Source of the cookies, session ids and nonces. Must be unpredictable in a real build (see the
     * NOT SECURE note above); tests use a seeded generator. */
    uint32_t (*rand32)(void* rand_user);
    void*     rand_user;
} NetConfig;

typedef struct {
    void (*on_connected)(void* user, int peer);
    void (*on_disconnected)(void* user, int peer, NetReason reason);   /* also for a failed connect (peer 0) */
    void (*on_reliable)(void* user, int peer, const uint8_t* data, size_t n);
    void (*on_unreliable)(void* user, int peer, uint8_t channel, const uint8_t* data, size_t n);
} NetCallbacks;

typedef struct {
    NetState state;
    uint32_t rtt_ms;              /* smoothed; 0 until the first sample */
    uint32_t datagrams_sent, datagrams_received, datagrams_acked;
    uint32_t reliable_resent;     /* reliable messages sent again after the first time */
    int      reliable_queued;     /* messages not yet acknowledged */
} NetPeerInfo;

/* ---- internals exposed so the endpoint can live in static memory (treat as private) ---- */
typedef struct { uint16_t seq, len; uint8_t sent; uint64_t last_sent_ms; uint8_t data[NET_MAX_RELIABLE_MSG]; } NetRelMsg;

typedef struct {
    bool active, confirmed;       /* confirmed: a valid DATA datagram has arrived from the peer */
    NetAddr  addr;
    uint32_t session, nonce, cookie;
    uint64_t last_recv_ms, last_send_ms, recv_latest_ms;
    bool     force_send;
    uint16_t send_seq;
    bool     have_recv;
    uint16_t recv_latest;
    uint32_t recv_bits;
    struct { uint16_t seq; uint8_t valid, acked; uint64_t sent_ms; } ring[64];
    uint32_t srtt_ms, rttvar_ms;
    bool     have_rtt;
    NetRelMsg rel[NET_REL_WINDOW];
    int      rel_first, rel_count;
    uint16_t rel_next_seq, rel_expected;
    uint8_t  unrel[NET_UNREL_BUF];
    int      unrel_len, unrel_count;
    uint32_t n_sent, n_recv, n_acked, n_resent;
} NetPeer;

typedef struct { bool used; NetAddr addr; uint32_t nonce, cookie; uint64_t created_ms; } NetPending;

typedef struct {
    NetConfig    cfg;
    NetCallbacks cb;
    void*        user;
    NetState     client_state;
    NetAddr      host_addr;
    uint32_t     nonce, cookie;
    bool         have_cookie;
    int8_t       client_slot;           /* slot the host assigned (from ACCEPT), -1 before that */
    uint64_t     connect_start_ms, last_handshake_ms;
    NetPeer      peers[NET_MAX_PEERS];
    NetPending   pending[NET_PENDING_MAX];
} NetEndpoint;

/* Returns false for an invalid config (missing send/rand32, bad max_peers, zero timeouts). */
bool net_init(NetEndpoint* ep, const NetConfig* cfg, const NetCallbacks* cb, void* user);

/* Client: start connecting. Returns false if not a client or already connecting/connected. */
bool net_connect(NetEndpoint* ep, NetAddr host, uint64_t now_ms);

/* Feed one received datagram. Anything malformed, from the wrong place or out of date is ignored. */
void net_receive(NetEndpoint* ep, const NetAddr* from, const uint8_t* data, size_t n, uint64_t now_ms);

/* Once per frame (or more): handshake retries, resends, keep-alives, timeouts, outgoing datagrams. */
void net_update(NetEndpoint* ep, uint64_t now_ms);

/* Queue a message. Return false if the peer is not connected, the message is empty or too big, or the
 * queue is full (reliable: window of NET_REL_WINDOW unacknowledged messages; unreliable: no room left in
 * the next datagram). */
bool net_send_reliable(NetEndpoint* ep, int peer, const void* data, size_t n);
bool net_send_unreliable(NetEndpoint* ep, int peer, uint8_t channel, const void* data, size_t n);

/* Tell the peer (best effort, sent three times) and close it locally with NET_REASON_LOCAL. */
void net_disconnect(NetEndpoint* ep, int peer);

bool net_peer_info(const NetEndpoint* ep, int peer, NetPeerInfo* out);

/* Client: the slot the host assigned to this machine (0 = first client = player 2), or -1 if not connected.
 * The lockstep local player number is this + 1. */
int  net_client_slot(const NetEndpoint* ep);

/* Sequence helper, exposed for tests: true if a is newer than b with 16-bit wrap-around. */
bool net_seq_newer(uint16_t a, uint16_t b);

#endif
