#ifndef NET_LOCKSTEP_H
#define NET_LOCKSTEP_H

/* Lockstep mode (option A in docs/NETPLAY_DESIGN.md): every machine runs the whole simulation and only
 * controller input is exchanged. A frame may run only when the input of EVERY player for that frame is known;
 * the wait for that is the barrier, hooked to the game's VIWaitForRetrace() (platform/vi.h).
 *
 * REQUIRES A DETERMINISTIC GAME. Given identical inputs every machine must reach identical state: fixed
 * timestep, seeded RNG that is advanced identically, fixed update order, no dependence on wall-clock time or
 * frame time. Whether the original game is like that is unknown until the decompilation reaches the main loop
 * (the design doc's "decision gate"). The state-hash check below exists to find out: it flags a desync at the
 * first hashed frame where the machines differ.
 *
 * Topology: the host sequences. Clients send their inputs to the host; once the host has all players' inputs for
 * frame f it broadcasts the "bundle" for f (everyone's input). A frame runs when its bundle is available. Works
 * for 2-4 players with the same code.
 *
 * Input delay D (frames): the pad sampled at the end of frame f is applied at frame f + 1 + D, so the round
 * trip to the host is hidden if D frames last longer than it. Frames 0..D start with neutral input everywhere.
 *
 * Transport-agnostic like session.h: the caller supplies a send function (normally net_send_unreliable on
 * channels LS_CH_INPUT / LS_CH_BUNDLE) and passes received messages to lockstep_on_message(). Inputs and
 * bundles are re-sent every update until acknowledged, so a lost datagram costs nothing but time.
 * NOT SECURE: see session.h. A frame number is a u32 (about two years at 60 fps).
 *
 * Failure: if a peer disconnects, the state hashes differ, or the window overflows, the status becomes
 * LS_FAILED and the barrier stops blocking (a hung game is worse). The game must check lockstep_status() and
 * leave the session; missing players then read as neutral. Losing one player ends a 3-4 player session; dropping a
 * player at an agreed frame is not implemented. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "platform/platform.h"    /* PlatInput */

#define LS_MAX_PLAYERS   4
#define LS_WINDOW        32
#define LS_MAX_DELAY     16
#define LS_CH_INPUT      1        /* client -> host */
#define LS_CH_BUNDLE     2        /* host -> client */
#define LS_HASH_RING     16
#define LS_INPUT_BYTES   13

typedef struct { uint32_t held; int8_t lx, ly, rx, ry; uint8_t touch; uint16_t tx, ty; } LsInput;

typedef enum { LS_RUNNING, LS_STALLED, LS_FAILED } LsStatus;
typedef enum { LS_FAIL_NONE, LS_FAIL_DISCONNECTED, LS_FAIL_DESYNC, LS_FAIL_OVERFLOW } LsFailure;

typedef bool (*LsSendFn)(void* user, int peer, uint8_t channel, const uint8_t* data, size_t n);

typedef struct {
    bool     is_host;
    int      num_players;         /* 2..4 */
    int      local_player;        /* host: 0. client: its slot + 1 (see net_client_slot) */
    int      input_delay;         /* 0..LS_MAX_DELAY */
    uint32_t hash_interval;       /* compare state hashes every N frames; 0 = never */
    uint32_t stall_ms;            /* report LS_STALLED after waiting this long (recoverable) */
    uint32_t resend_ms;           /* resend unacknowledged inputs/bundles after this long; 0 = 20 */
    LsSendFn send;
    void*    send_user;
    void   (*on_desync)(void* user, uint32_t frame, int player);   /* optional */
    void*    cb_user;
} LsConfig;

typedef struct {
    LsConfig cfg;
    uint32_t frame;               /* the frame the game is running or about to run */
    uint32_t bundles;             /* bundles [0, bundles) are complete and known here */
    uint32_t next_local;          /* next frame to schedule this machine's input for */
    uint32_t next_in[LS_MAX_PLAYERS];        /* host: inputs of player p known for frames < next_in[p] */
    uint32_t acked_bundle[LS_MAX_PLAYERS];   /* host: client p has acknowledged bundles < this */
    uint32_t acked_in;            /* client: host has acknowledged our inputs for frames < this */
    LsInput  inp[LS_MAX_PLAYERS][LS_WINDOW];
    LsInput  bundle[LS_WINDOW][LS_MAX_PLAYERS];
    LsInput  prev[LS_MAX_PLAYERS];           /* agreed input of the previous frame (for "pressed this frame") */
    /* what was last sent to each peer, so a message goes out only when something changed or a resend is due */
    bool     sent_once[LS_MAX_PLAYERS];
    uint32_t last_first[LS_MAX_PLAYERS], last_end[LS_MAX_PLAYERS], last_ack[LS_MAX_PLAYERS];
    uint64_t last_send_ms[LS_MAX_PLAYERS];
    LsStatus status;
    LsFailure failure;
    uint32_t failed_frame;
    int      failed_player;
    bool     progress_init;
    uint32_t progress_frame;
    uint64_t progress_ms;
    /* state hashes */
    struct { bool set; uint32_t frame, value; } own_hash[LS_HASH_RING];
    struct { bool valid, checked; uint32_t frame, value; } peer_hash[LS_MAX_PLAYERS];
    uint32_t stat_stalls, stat_msgs_in, stat_msgs_bad, stat_msgs_out;
} Lockstep;

/* Returns false for an invalid config. */
bool lockstep_init(Lockstep* ls, const LsConfig* cfg);

/* Call when the game finishes frame `frame`, with this machine's live pad (for frame + 1 + D) and, if the game
 * can, a hash of its simulation state after the frame. Advances to the next frame. Returns false if the session
 * has failed (the frame still advances). */
bool lockstep_end_frame(Lockstep* ls, const LsInput* live, bool have_hash, uint32_t hash);

/* True when the frame can run (all inputs known) or the session has failed. Never blocks. */
bool lockstep_ready(const Lockstep* ls);

/* Once per tick, any rate: sends inputs/bundles that are not acknowledged yet, tracks stalls. */
void lockstep_update(Lockstep* ls, uint64_t now_ms);

/* Feed a message received on LS_CH_INPUT (host, peer = client's peer index) or LS_CH_BUNDLE (client, peer 0). */
void lockstep_on_message(Lockstep* ls, int peer, uint8_t channel, const uint8_t* data, size_t n);

/* Tell the core a peer has gone (session on_disconnected). */
void lockstep_on_peer_disconnected(Lockstep* ls, int peer);

LsStatus  lockstep_status(const Lockstep* ls);
LsFailure lockstep_failure(const Lockstep* ls, uint32_t* frame, int* player);

/* The agreed input of `player` for the current frame; neutral if the frame is not ready, the player is
 * out of range or the session failed. `down` is derived from the previous frame's input. Returns whether the
 * player is in the game. */
bool lockstep_player_input(const Lockstep* ls, int player, PlatInput* out);

void lockstep_input_from_plat(const PlatInput* in, LsInput* out);
/* The conversion the game sees, shared with replays (net/replay.h) so a replay feeds exactly what the live game got:
 * `down` is the buttons held now and not in prev_held. */
void lockstep_input_to_plat(const LsInput* in, uint32_t prev_held, PlatInput* out);
/* The 13-byte wire form (big endian). Decode returns false for a value no real pad produces (unknown button bits,
 * a stick at -128, touch coordinates off the screen, touch data without touch). */
void lockstep_input_encode(uint8_t out[LS_INPUT_BYTES], const LsInput* in);
bool lockstep_input_decode(const uint8_t in[LS_INPUT_BYTES], LsInput* out);

/* ---- the active session, used by VIWaitForRetrace() and plat_input_poll_player() ---- */
typedef struct {
    bool (*sample)(void* user, LsInput* out);                 /* live pad; NULL = plat_input_poll */
    void (*pump)(void* user, uint64_t now_ms);                /* receive datagrams, run the session, call lockstep_update */
    bool (*hash)(void* user, uint32_t* out);                  /* simulation state hash; NULL = none */
    void* user;
} LsHooks;

void       lockstep_install(Lockstep* ls, const LsHooks* hooks);
void       lockstep_uninstall(void);
Lockstep*  lockstep_installed(const LsHooks** hooks_out);
/* plat_input_poll_player() routes here: true if a session is installed (out is filled for any player). */
bool       lockstep_installed_input(int player, PlatInput* out, bool* in_game);

#endif
