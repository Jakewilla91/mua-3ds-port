# Netplay design: how the host's game state reaches the clients

Status: design, with milestone 1 (session layer) implemented and tested on the PC against a simulated network. Everything else here is not implemented; the pad-input transport is described in `docs/NETPAD.md`.
All numbers are estimates; 3DS wifi throughput and latency have not been measured.
Much depends on how the original game's simulation is built, which is unknown until the decompilation
starts (no game files yet). Those dependencies are marked **[needs game]**.

## 0. Decisions (from the project owner)
- Targets: 3DS clients first; PC client is a stretch goal.
- Internet play is wanted (not LAN only).
- Each client keeps its own character progression (its own save).
- Two players first; three and four players are stretch goals.
These raise the bar on three things the first draft treated lightly: latency (section 6), security and
connectivity (section 7), and who owns what data (section 8).

## 1. Constraints
- Link: 3DS 802.11g wifi, UDP. LAN: expect 5-30 ms latency with spikes. Internet: expect 30-150 ms round trip,
  jitter, 1-5% loss, reordering, and NATs on both ends.
- Frame budget 16.7 ms (60 fps) or 33 ms (30 fps) on a 268 MHz (old) / 804 MHz (New) ARM11; networking
  work per frame must be small (a few hundred microseconds).
- Memory is tight on an old 3DS, so no large per-client history buffers.
- The Wii game ran ONE simulation with up to four local controllers. We must add a way to run the same
  sim on several machines.
- Clients are 3DS consoles, all with the same floating-point behavior.

## 2. Options considered
| Option | How | For | Against |
|---|---|---|---|
| A. Lockstep | every machine runs the full sim; only inputs are exchanged | tiny bandwidth, no entity model needed | needs a deterministic sim (fixed timestep, seeded RNG, fixed update order, no frame-time-dependent physics); the slowest player stalls everyone; any desync is fatal and hard to find **[needs game]** |
| B. Rollback | A plus save/restore of the whole sim state | hides latency | needs cheap full-state save/restore and determinism; heavy on a 3DS |
| C. Host-authoritative replication | only the host runs the sim; clients receive snapshots, predict their own character | tolerates non-determinism, a slow client cannot stall the host, cheat/desync cannot fork the world | needs an entity model (what to replicate); more bandwidth; remote entities lag by the interpolation delay |
| D. Video streaming | host renders, clients display | no sim on clients | no: encode cost and latency on 3DS |

**Recommendation: C**, because it needs the least from the original code's determinism, which is the
biggest unknown. Keep A as a possible later optimization if the decompiled sim turns out deterministic.
**Decision gate:** after the decompile reaches the main loop, audit for RNG use, variable `dt`, and update
order. If it is fully deterministic and cheap to hash, reconsider A for bandwidth.

## 3. Roles and flow
- Host = player 1, runs the authoritative sim at a fixed tick (30 or 60 Hz, whichever the original uses
  **[needs game]**). First target: 1 client (2 players). The protocol and slot tables are written for 3
  clients so 3-4 players is a content/bandwidth question later, not a redesign.
- Client sends input; renders the world from snapshots; predicts only its own character.
- Level start: host sends {level id, RNG seed, player slots, protocol version}. Every machine loads the
  level from its own game files, then sends "ready"; the host starts the tick when all are ready (or after
  a timeout, dropping stragglers). Clients never run enemy AI or physics.

## 4. Channels (on top of UDP; one socket per machine)
1. **Input** client -> host, every client tick, unreliable. Each packet carries the last 3 inputs
   (tick numbers included) so one or two lost packets cost nothing. Replaces the single-state netpad packet
   (new packet version).
2. **Snapshot** host -> client, 15-20 Hz, unreliable, delta-compressed against the last snapshot the client
   acknowledged.
3. **Events** both ways, reliable and ordered (sequence number, ack bits, resend after ~2x RTT): spawn,
   despawn, pickup, ability cast, boss phase, dialogue/cutscene start, level exit, player join/leave.
   Events are for things that must happen exactly once; positions are never events.
4. **Control**: hello/challenge/accept, ping for RTT and tick-offset estimation, disconnect.

Every datagram carries: protocol version, session token, channel, sequence, ack of the peer's latest
sequence plus a 32-bit ack bitfield. Max datagram payload 1200 bytes (fragmenting a snapshot by entity
priority instead of IP fragmentation).

## 5. Snapshot contents
Network-relevant entities (players, enemies, projectiles, pickups, destructibles, bosses) get a stable
16-bit id with a generation counter. Static level geometry is assumed identical on all machines.

Per entity (quantized):
| field | size | note |
|---|---|---|
| id | 2 B | omitted in sorted delta runs |
| position x,y,z | 3 x 2 B | 16-bit fixed point over the level bounds (about 6 mm per step for a 400 m level) |
| yaw | 1 B | 360/256 degrees |
| animation id + normalized time | 2 B | client plays the animation locally, so animation data is not sent |
| health (quantized) | 1 B | |
| state flags | 1 B | stunned, grabbed, dead, ... |
About 15 B per entity with id. Velocity is not sent; clients derive it from consecutive snapshots.

Budget (estimate): 60 active entities, 20 Hz.
- full snapshot: 60 x 15 B = 900 B, about 18 KB/s (144 kbit/s) per client, about 430 kbit/s total host upload for 3 clients;
- delta, half the entities changing: about 450 B, about 9 KB/s (75 kbit/s) per client, about 225 kbit/s total.
Both are well under what wifi should carry, but measure on a real 3DS before trusting that.

Priority when a snapshot would exceed 1200 B: players, then entities near any player or on screen, then
the rest, with a per-entity "starvation" counter so far entities still update.

## 6. Client side
- **Own character**: applies local input immediately (prediction). Each snapshot carries the last input tick the
  host processed; the client rewinds to the host's state for that tick and replays the unacknowledged inputs.
  If the error is small, blend it out over a few frames; if large (teleport, knockback), snap.
  Needs the character controller as a function `step(state, input, dt)` that can run on its own **[needs game]**.
- **Everything else**: interpolated between the two most recent snapshots, rendered about 100 ms in the past
  (two snapshot intervals at 20 Hz); extrapolation limited to ~100 ms, then freeze.
- **Hits and damage**: the host decides. The client may play a predicted hit flash and sound immediately; damage
  numbers, health, and deaths come from the host. If the host disagrees, the predicted effect is only cosmetic.
- **Camera, HUD, audio listener** are local.
- **Time**: clients estimate the host tick from RTT/2 and keep a smoothed offset; no hard clock sync.
- **Internet tuning**: at 100 ms+ round trip, prediction of the own character matters more than anything else.
  The interpolation delay adapts to measured jitter (about 2 snapshot intervals plus a jitter margin, clamped to
  100-250 ms). The snapshot rate drops under loss or low bandwidth (20 -> 10 Hz) before quality does.
  Actions with a long wind-up (attacks, abilities) start immediately on the client (animation and sound); the
  host confirms. If the host rejects one, the client cancels it.

## 7. Connection, internet play, security
Internet play changes the earlier "trusted LAN, no encryption" stance. Staged so each step is usable on its own:

**Stage 1: direct connect.** The client enters the host's address and port (software keyboard). Works on a LAN
and over the internet if the host forwards a UDP port. No server needed. LAN discovery by broadcast beacon.

**Stage 2: rendezvous + NAT hole punching.** A small public server (UDP, one process) lets a host register a
short room code (for example 6 characters); the client enters the code. The server tells each side the
other's public address and both send packets to each other to open their NATs. Needs someone to run the server
**[decision: who hosts it and pays for it]**. Fails for some NAT types (symmetric NAT on either side).

**Stage 3: relay fallback.** When punching fails, both sides send through the server, which forwards the
datagrams. It costs bandwidth on the server (two players at 100 kbit/s each is small; four players more)
and adds latency. With encryption (below) the relay cannot read or change the traffic.

**Encryption and authentication (needed before Stage 2 ships).** Anything reachable from the internet will be
probed. Plan: an authenticated key exchange in the handshake (X25519) and authenticated encryption of every
datagram (a ChaCha20-Poly1305 style AEAD) with a per-direction counter used as the nonce, which also rejects
replays. A small permissively licensed library such as Monocypher fits the 3DS (license and size to be verified
before vendoring). The host identifies itself by the room code plus a public key the server hands out;
clients pin it for the session. 3DS random numbers: libctru's PS service is believed to provide secure random
bytes; **unverified**, and Azahar may not emulate it, so a fallback entropy source must be chosen and
reviewed. This protects against eavesdropping and injection, not against a malicious peer who owns a real
session slot; that is what host authority and validation (section 8) are for.

**Privacy.** In direct and hole-punched modes each player learns the other's public IP. Relay-only mode hides it;
offer it as an option.

**Failure handling.** A client silent for 4 s on the internet (2 s on LAN) is dropped (the host's slot can switch to AI
or despawn **[needs game]**). A host silent for 6 s ends the session for clients. A reconnect within 20 s
with the same session key resumes with a full snapshot. Join in progress: full snapshot plus the event log
since level start, or wait for the next checkpoint **[needs game]**.

**Rights note.** Running a public matchmaking or relay service, and distributing builds that connect to it,
is a separate matter from the consent already described for the port itself. It belongs in
`docs/RIGHTS_CHECKLIST.md` (not yet written) before any public build.

## 8. Progression: each client keeps its own
Everything the character earns lives in that player's own save. The host's save holds the campaign state
(story and mission progress, host character).

- **Handshake:** the client sends its character profile: a version number, character ID, level, equipped
  item IDs and unlock flags, with a checksum. It sends **IDs and levels, never computed stats.** The host
  derives stats from its own game data, so a client cannot claim a stat value the game could not produce
  (it can still claim items it does not own; see below).
- **Grants:** XP, currency, loot and unlocks are decided by the host and sent to the earning client as reliable
  events carrying a grant ID (session, counter). The client applies each grant ID once to its own save, so a
  resent or duplicate event cannot pay twice.
- **Saving:** the client writes its save at checkpoints, using write-to-temp-then-rename so a disconnect or crash
  cannot corrupt it. A client that drops mid-level keeps the grants it already applied.
- **Host-side validation:** the host rejects a profile whose version is unknown, whose level or item IDs do not
  exist or are out of range, or whose checksum is wrong. Whether it also checks that the items are plausible for
  that level is a policy choice; a modified save can always own items it should not.
- **Trust:** progression is local and the host does not verify ownership, so play with people you trust. Making
  it cheat-resistant would need a server-side record of progression, which is out of scope.
- **Story credit (decided):** a client earns mission and story completion credit in its own save, as long as it has
  already finished the previous prerequisite level on that same difficulty. The character profile therefore
  also carries the client's completed levels per difficulty.
  - The host sends a reliable "level complete" event (level, difficulty, grant ID) to every connected client.
  - The client's own save is the judge: on receipt it checks its own record, applies the credit if the
    prerequisite is done on that difficulty, and otherwise ignores the credit (it still keeps XP, loot and
    character progress). Events arrive in order, so finishing two levels in a row in one session credits both.
  - A client that is not connected when the level completes gets no credit, except that one reconnecting
    within the 20 s resume window is sent the pending event.
  - The prerequisite map (which level unlocks which) comes from the game's own data **[needs game]**.
  - XP, loot and character progress are earned by every client as they happen, with no prerequisite.

## 9. Code layout and testing
Pure C in `src/net/` so it runs on the host build and under the existing ASan/UBSan checks; only `plat_netio_*`
touches sockets:
- `session.c`: handshake, ack bits, reliable event channel, ping.
- `crypto.c` (vendored library plus a thin wrapper): key exchange, per-datagram encryption, replay rejection.
- `rendezvous/` (separate small server program, host-testable): room codes, address exchange, relay.
- `profile.c`: character profile encode/validate and grant-ID tracking.
- `snapshot.c`: entity quantization, delta encode/decode against a baseline, priority and fragmentation.
- `interp.c` / `predict.c`: snapshot buffer, interpolation, input history and reconciliation.
- `replication.h`: the hooks the game implements (list entities with stable ids; read and write an entity's
  replicated fields; spawn/despawn by type) **[needs game]**.

Tests: a simulated link (`netio` fake with configurable loss, delay, jitter, duplication, reordering) driven
by a fixed clock. Properties to check: snapshot codec round-trips; delta decoding reconstructs the host state
under 30% loss; tampered, truncated or replayed encrypted datagrams are rejected; a duplicate grant ID is
applied once; reliable events arrive exactly once and in order under loss and reordering; the bandwidth stays
within budget for N entities; no packet bytes beyond the declared length are read (fuzzed decode).

## 10. Milestones
1. **DONE (host-tested; never run on a 3DS):** session layer (handshake, acks, reliable events) + simulated link and tests. See "Milestone 1 as built" below.
2. Direct connect over the existing netio (LAN and port-forwarded internet), still no encryption: for
   measurement only, never as a release.
3. Encryption layer and tests (tamper, replay, truncation). Required before anything is exposed publicly.
4. Snapshot codec with synthetic entities (delta, priority, fragmenting), tests and a bandwidth report.
5. Interpolation and prediction on the smoke-test scene (synthetic entities, one controllable), two Azahar
   instances locally, then a simulated 100 ms / 3% loss link. Real 3DS wifi and internet measurements when you
   have a console.
6. Rendezvous server, hole punching, relay fallback.
7. Profile handshake, grants and saving on top of the real game's character data (after decompilation).
8. Hook into the real game (entity list and controller step, after decompilation).
Stretch: 3-4 players, PC client.

## 11. Open questions
- Who runs the rendezvous/relay server, and is paying for it acceptable? Without one, internet play means port
  forwarding by the host (Stage 1 only).
- Can a client join a level it has not unlocked (it would play, earn XP and loot, but get no story credit)?
  Or does the host refuse the join?
- Is a modified client allowed to claim items it does not own (the "trust friends" policy above), or should the
  host reject any item ID that is not plausible for the claimed level?
- PC client (stretch): it needs a real renderer and audio backend for the host build, which is headless today.
  Float differences between PC and 3DS do not matter for replication (option C), only for a lockstep design.
- Does the original game run its sim at 30 or 60 Hz, and is its update order fixed? **[needs game]**

## 12. Milestone 1 as built
Code: `include/net/session.h`, `src/net/session.c`; simulated network `tests/simlink.c`; tests `tests/test_net_session.c`.
It matches section 4 with these details:
- Transport-agnostic: the caller feeds in received datagrams and supplies a send callback, so it works over
  `plat_netio` or the simulated link. Not yet connected to `plat_netio` or to the game.
- 20-byte header: magic, version, type, session id, datagram sequence, ack, 32-bit ack bitfield, cumulative
  reliable ack, and an **ack delay** (how long the sender sat on the ack). Round-trip time subtracts it, so an
  idle peer that only acknowledges on its keep-alive timer does not inflate the measurement.
- Handshake: HELLO, CHALLENGE (cookie), CONNECT, ACCEPT (session id, slot), or REJECT (full / wrong build).
  The host remembers up to 8 half-open handshakes and sends nothing to an address that guesses a cookie.
- Reliable channel: window of 32 messages of up to 256 bytes, ordered, exactly once. Every resend bundles all
  unacknowledged messages oldest-first, so the receiver always gets a usable prefix. Resend timer follows the
  measured round-trip time.
- Unreliable channel: delivered at most once; datagrams older than 32 behind the newest are dropped.
- Timeouts, keep-alives, explicit disconnect (sent three times), client restart at the same address.
- Wire format is big-endian, hand-written shifts (no byte-swap builtins, so it is endian-independent).

Tested against loss up to 50%, 30% duplication, 5-80 ms jitter (reordering), blackholes, sequence
wrap-around (datagram and message numbers), replayed and wrong-address and wrong-session datagrams,
100,000+ garbage and mutated datagrams in every state, all under ASan and UBSan. Breaking the duplicate check,
the ordering check, the resend logic, or the session check each makes the tests fail.

**Known gaps, on purpose:**
- NOT SECURE: cookie and session id are plaintext. Milestone 3 replaces them. Do not expose to the internet.
- The `rand32` callback is supplied by the caller; the real source for the 3DS is not chosen yet.
- No connection resume after a timeout, no fragmentation, no congestion control, no NAT handling.
- Timings were only tested in simulated time. Real 3DS wifi behavior is unmeasured.

## 13. Lockstep barrier at VIWaitForRetrace()
Status: built and host-tested over the simulated network; not connected to real sockets, not run on a 3DS.
This is option A from section 2, added as an OPTIONAL mode next to the host-authoritative design. The decision gate
in section 2 still applies: lockstep only works if the original game is deterministic, which is unknown until the
decompilation reaches the main loop.

**Hook.** `VIWaitForRetrace()` (`include/platform/vi.h`, `src/platform/common/vi.c`) keeps the Wii SDK's name so
decompiled code links unchanged.
- No session installed: returns immediately (frame pacing stays with `plat_frame_begin/end`).
- Session installed: ends the current frame (publishes the live pad, records the game's state hash if a hash hook
  exists), then blocks, pumping the network, until every player's input for the next frame is known. It never hangs:
  it returns if the session fails or `plat_quit_requested()` is true.
- While installed, `plat_input_poll_player(n)` returns the agreed, delayed inputs of ALL players, player 0
  included, so every machine sees the same thing. The live pad is only read inside the hook.

**Core** (`include/net/lockstep.h`, `src/net/lockstep.c`, transport-agnostic, over the session layer's unreliable
channels):
- The host sequences: clients send inputs to the host; when the host has everyone's input for frame f it broadcasts
  the bundle for f. Works for 2-4 players with the same code.
- Input delay D (0-16 frames): the pad sampled at the end of frame f applies at frame f + 1 + D. Frames 0..D run on
  neutral input everywhere. Pick D so that D frames last longer than the round trip (D=3 is 50 ms at 60 fps).
- Inputs and bundles are resent until acknowledged and a message only goes out when something changed or a resend
  is due, so an idle session is quiet.
- State hash check: the game gives a hash of its state after each frame; every `hash_interval` frames the machines
  compare. The first mismatch fails the session with LS_FAIL_DESYNC and the frame number. This is also how to find out
  whether the original game is deterministic.
- Failure (peer gone, desync, window overflow) sets LS_FAILED; the barrier stops blocking and missing players read as
  neutral. The game must check `lockstep_status()` and leave. Losing one player ends a 3-4 player session; dropping a
  player at an agreed frame is not implemented.
- Stalls (waiting longer than `stall_ms`) are reported as LS_STALLED and clear on their own when input arrives.

**Assumptions to verify once the game is decompiled** (marked [needs game]):
- It calls VIWaitForRetrace once per frame, after the frame's update and before reading pads for the next one.
- The simulation is deterministic: fixed timestep, seeded RNG advanced identically, fixed update order, no use of
  wall-clock time. If it is not, lockstep will desync and section 3-6 (host-authoritative replication) is the path.
- Reading the pad happens only through the hooked pad functions (the live pad must not be read elsewhere).

**Not built yet** (needed before this runs on real hardware):
- the pump that feeds datagrams from `plat_netio` into `net_receive`, runs `net_update` and `lockstep_update` (this
  is milestone 2) and the code that creates the session from config and installs it with `lockstep_install()`;
- encryption (milestone 3); the session is still plaintext;
- a reconnect or join-in-progress path (lockstep needs every machine to start from the same state).

**Tested** (`tests/test_lockstep.c`, `tests/test_vi.c`, under ASan/UBSan): 2, 3 and 4 players on links with up to 40%
loss, 20% duplication and 5-80 ms jitter, with input delay 0 to 16; identical state and identical agreed inputs on
every machine; stall and recovery; disconnect without a hang; desync detected at the right frame on both sides;
a console that freezes for 0.9 s; window overflow; 200,000 garbage messages; the hook blocking, not blocking,
quitting, and failing. Breaking the barrier, the delay, the hash compare, the all-players check, or the hook each makes
the tests fail.
