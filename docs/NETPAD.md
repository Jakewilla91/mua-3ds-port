# Remote controllers for players 2-4 (UDP / 3DS SOC)

`plat_input_poll_player(n, &in)` is the game's hook: player 0 is the local pad, players 1..3 (on-screen
players 2..4) come from the network. Game code calls it once per frame, after `plat_netpad_update()`.

## Roles
- **host**: listens on a UDP port. Remote machines send their pad state; slots 1..3 are filled from them.
- **client**: sends this machine's pad every frame to a host, claiming slot 2, 3 or 4.

Networking is off unless a config file exists. (This file is hand-written plain text; it is the one save slot that still accepts a raw file, while a damaged container is refused.) Contents (all keys optional except as noted):

    role=host            # or client, or off
    port=4950            # host: listen port. client: host's port
    host=192.168.1.20    # client only
    player=2             # client only: 2..4

Where the file lives: 3DS `sdmc:/mua_save_netpad.bin`; host build `./save_netpad.bin`.

## Testing without a second 3DS
Run the 3DS build as host, then from a PC on the same network:

    python3 tools/netpad/netpad_send.py <3ds-ip> --player 2 --buttons A --seconds 10

While player 2 holds A the top screen's background turns red; player 3 green; player 4 blue. The log
(`sdmc:/mua3ds.log`) shows `netpad: player 2 connected` and later `timed out`.

## Behavior and limits
- Multi-byte fields are big-endian (network byte order), swapped with `__builtin_bswap16/32` on little-endian
  machines (version 2 of the packet; version 1 was little-endian and is rejected).
- Packet format and validation rules: `include/platform/netpad.h`. Malformed packets are dropped and counted.
- A player with no packet for 1 s is disconnected and reads as neutral (no stuck buttons).
- A slot is bound to the first address that claims it; another sender is ignored until the first times out.
- No authentication or encryption. Trusted LAN only. UDP source addresses can be spoofed.
- "down" edges are derived from "held" changes on the receiving side; a press shorter than the gap between
  two received packets can be lost.
- Latency, rollback and gameplay sync are not addressed here. This carries pad state only.

## Verified / unverified
- Verified (host tests, loopback UDP): packet codec, config parser, host and client logic, timeout, stale and
  wrong-source handling, sequence wrap-around.
- NOT run anywhere: `src/platform/n3ds/netio_n3ds.c` (socInit, sockets) in Azahar or on hardware.

## Behavior under a bad network (tests/test_netpad_lossy.c)

Run on a simulated network with virtual time (`tests/netio_sim.c`, impairment model in `tests/impair.h`: independent and bursty loss,
duplication, jitter, deliberate reordering, corruption, truncation, scheduled one-way or two-way outages). Measured, not assumed:

- **State never goes backwards or ahead**, at 20% loss + 20% duplication + 20% reordering + burst dropouts: the host's view of a
  remote pad is monotonic in the sequence number, and every datagram that arrives is counted exactly once (ok / stale / bad / wrong source).
- **Short presses are the weak spot.** A press survives unless every packet carrying it is lost: at 30% loss with jitter a one-frame press
  is seen 66% of the time, a 3-frame press 96%, a 10-frame press 100%. Jitter larger than a frame is enough on its own: with NO loss and
  25 ms jitter a one-frame press is seen only 93% of the time, because the press and the release behind it can swap places and the late
  press is dropped as stale. With steady delay and no loss it is 100%. (Fix, if it matters: send the last few frames' `down` edges in every
  packet.)
- **No integrity check on the wire.** With 30% of datagrams corrupted and 10% truncated, truncated ones are never accepted, and every
  accepted pad state stays inside the valid ranges, but 14% of the corrupted datagrams (165 of 1168) still decoded and were accepted with
  wrong contents (a flipped bit in a button or stick byte is still a valid packet). On a real network UDP's own checksum catches almost
  all of this; the test shows what the application layer does NOT catch.
- **Outage and reconnect:** a slot times out to neutral input after `PLAT_NETPAD_TIMEOUT_MS`, comes back by itself when packets return,
  and a held button is reported as newly pressed again after the reconnect. While the real player is silent the slot is free, so another
  sender can take it (unauthenticated, as documented above).

### Open option: a per-datagram CRC-32 (not done, owner undecided)

A CRC-32 on every datagram would reject the corrupted-but-still-valid packets measured above (14% of corrupted ones were accepted) and
would stop corruption from reaching lockstep, where today it ends the game with a detected desync. It is available whenever wanted.
Cost and scope: a wire-format change (netpad packet: bump `PLAT_NETPAD_VERSION`, 4 more bytes or reuse the reserved bytes; session/lockstep
datagrams: a trailer checked in `net_receive`), the matching change in `tools/netpad_send.py`, and updated tests (the simulator already
measures the before/after: `tests/test_netpad_lossy.c`, `run_impaired_ex` in `tests/test_lockstep.c`). `plat_crc32` already exists in
`src/platform/common/savefile.c`. A CRC only catches accidents; it does not stop a deliberate sender (that needs the authenticated
handshake from the review).
