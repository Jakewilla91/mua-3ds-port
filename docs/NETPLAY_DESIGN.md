# Netplay design: how the host's game state reaches the clients

Status: DESIGN ONLY. Nothing here is implemented except the pad-input transport (`docs/NETPAD.md`).
All numbers are estimates; 3DS wifi throughput and latency have not been measured.
Much depends on how the original game's simulation is built, which is unknown until the decompilation
starts (no game files yet). Those dependencies are marked **[needs game]**.

## 1. Constraints
- Link: 3DS 802.11g wifi, shared LAN, UDP. Expect 5-30 ms latency with spikes, some loss, reordering.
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
  **[needs game]**). Up to 3 clients.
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

## 7. Connection, discovery, failure
- Discovery: UDP broadcast beacon from the host on the LAN, shown in a list, so no IP typing. (The software
  keyboard can still be used for a manual IP.)
- Handshake with a random session token chosen by the host (hello, challenge, accept). This replaces the
  "first sender wins" slot binding in netpad. It stops accidental cross-talk, not attackers: still no encryption,
  trusted LAN only.
- A client silent for 2 s is dropped (the host's character for that slot can switch to AI or despawn
  **[needs game]**). A host silent for 3 s ends the session for clients and returns them to the menu.
- Join in progress: new client gets a full snapshot plus the event log since level start (or waits for the next
  checkpoint **[needs game]**).
- Save data: the host owns campaign progress; clients do not write the campaign save. Whether clients keep
  character progression (levels, unlocks) is an open product question.
- A debug mode sends a hash of selected sim state every second so a prediction/replication error shows up in logs.

## 8. Code layout and testing
Pure C in `src/net/` so it runs on the host build and under the existing ASan/UBSan checks; only `plat_netio_*`
touches sockets:
- `session.c`: handshake, ack bits, reliable event channel, ping.
- `snapshot.c`: entity quantization, delta encode/decode against a baseline, priority and fragmentation.
- `interp.c` / `predict.c`: snapshot buffer, interpolation, input history and reconciliation.
- `replication.h`: the hooks the game implements (list entities with stable ids; read and write an entity's
  replicated fields; spawn/despawn by type) **[needs game]**.

Tests: a simulated link (`netio` fake with configurable loss, delay, jitter, duplication, reordering) driven
by a fixed clock. Properties to check: snapshot codec round-trips; delta decoding reconstructs the host state
under 30% loss; reliable events arrive exactly once and in order under loss and reordering; the bandwidth stays
within budget for N entities; no packet bytes beyond the declared length are read (fuzzed decode).

## 9. Milestones
1. Session + reliable channel + simulated link, tests. No game knowledge needed.
2. Snapshot codec with synthetic entities (delta, priority, fragmenting), tests and a bandwidth report.
3. Interpolation and prediction on the smoke-test scene: a few synthetic entities and one controllable one,
   host and client as two Azahar instances, visible on screen. Real 3DS wifi measurement when you have a console.
4. Hook into the real game after the decompilation exposes the entity list and the controller step.

## 10. Open questions
- Is a PC client ever wanted, or only 3DS? (PC would drop the shared-float-behavior assumption.)
- Is internet play wanted, or LAN only? Internet needs NAT traversal or a relay and real security.
- Does the original game run its sim at 30 or 60 Hz, and is its update order fixed? **[needs game]**
- Should clients keep their own character progression, or play only on the host's save?
- Is two-player-only an acceptable first target? It would simplify priority and bandwidth.
