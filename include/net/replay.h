#ifndef NET_REPLAY_H
#define NET_REPLAY_H
/* Input replays for lockstep (src/net/replay.c).
 *
 * A lockstep game is a pure function of its agreed input stream: the pad of every player for every frame. A replay is that
 * stream plus the periodic state hashes the live session compared. Uses:
 *   - find out whether the decompiled game IS deterministic: run it twice from the same replay and compare hashes
 *     (replay_first_divergence names the first frame that differs);
 *   - reproduce a desync or a bug found in a netplay session on one machine, with no network;
 *   - regression tests: a stored replay plus its expected hashes pins the simulation's behavior.
 *
 * Recording: call replay_add once per frame the game runs, with the agreed inputs of all players for that frame (the
 * session's bundle) and the state hash after the frame, if the game computed one. Playback: replay_input gives a player's
 * PlatInput for a frame, with the same `down` derivation the live game saw.
 *
 * File format (version 1, little endian):
 *     "MUAR"  u16 version  u8 players (2..4)  u8 input delay  u32 hash interval  u32 frames           (16 bytes)
 *     per frame: players x 13-byte input (the lockstep wire form), u8 has_hash (0/1), u32 hash if has_hash
 *     u32 CRC-32 of everything before it
 * A damaged file is refused, never partly loaded: the CRC (header included), the declared frame count against the real
 * length (a lying header cannot make the decoder allocate more than the file can hold) and every input's validity are checked. */
#include "net/lockstep.h"

#define REPLAY_HEADER_BYTES 16
#define REPLAY_TRAILER_BYTES 4
#define REPLAY_MAX_FRAMES   (1u << 22)           /* about 19 hours at 60 fps */

typedef struct { LsInput in[LS_MAX_PLAYERS]; bool has_hash; uint32_t hash; } ReplayFrame;

typedef struct {
    int      players, delay;
    uint32_t hash_interval;
    uint32_t frames, cap;
    ReplayFrame* f;
} Replay;

typedef enum { REPLAY_OK, REPLAY_BAD_MAGIC, REPLAY_BAD_VERSION, REPLAY_TRUNCATED, REPLAY_CORRUPT, REPLAY_BAD_HEADER } ReplayStatus;

/* Room for cap_frames frames (1..REPLAY_MAX_FRAMES). False on a bad argument or out of memory (the Replay is empty and safe to free). */
bool replay_init(Replay* r, int players, int delay, uint32_t hash_interval, uint32_t cap_frames);
void replay_free(Replay* r);                                    /* safe on a zeroed or freed Replay */
/* in[] has `players` entries. False when the recording is full (nothing added). A hash is stored only if have_hash. */
bool replay_add(Replay* r, const LsInput* in, bool have_hash, uint32_t hash);

size_t replay_encoded_size(const Replay* r);
bool   replay_encode(const Replay* r, uint8_t* out, size_t cap, size_t* n);
ReplayStatus replay_decode(const uint8_t* data, size_t n, Replay* out);   /* out is filled only on REPLAY_OK; free it */

/* The input a live game would have seen for `player` at `frame`; false (out neutral) if either is out of range. */
bool replay_input(const Replay* r, uint32_t frame, int player, PlatInput* out);

/* Compare two recordings. Returns true if identical for the first `frames` frames (inputs, and hashes where both have one);
 * otherwise false with *frame = the first frame that differs. frames beyond either length count as a difference. */
bool replay_same(const Replay* a, const Replay* b, uint32_t frames, uint32_t* frame);

/* Check a re-run against the recorded hashes. own[i] is the hash this run computed after frame i (n entries). Returns true if
 * every recorded hash within the first n frames matches; otherwise false with *frame = the first frame that differs. */
bool replay_first_divergence(const Replay* r, const uint32_t* own, uint32_t n, uint32_t* frame);

#endif
