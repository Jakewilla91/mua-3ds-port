# Remote controllers for players 2-4 (UDP / 3DS SOC)

`plat_input_poll_player(n, &in)` is the game's hook: player 0 is the local pad, players 1..3 (on-screen
players 2..4) come from the network. Game code calls it once per frame, after `plat_netpad_update()`.

## Roles
- **host**: listens on a UDP port. Remote machines send their pad state; slots 1..3 are filled from them.
- **client**: sends this machine's pad every frame to a host, claiming slot 2, 3 or 4.

Networking is off unless a config file exists. Contents (all keys optional except as noted):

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
