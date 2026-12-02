#ifndef PLATFORM_NETPAD_H
#define PLATFORM_NETPAD_H

/* Controllers for players 2..4 over UDP (3DS: through the SOC service).
 *
 * Player 1 (index 0) is this machine's own pad. Players 2..4 (indices 1..3) are remote:
 *   - HOST role:   listens on a UDP port; remote machines send their pad state as player 2, 3 or 4;
 *                  plat_input_poll_player(1..3) returns the latest state received.
 *   - CLIENT role: sends this machine's pad (player index 0) to a host, claiming one of the slots 1..3.
 * A machine is one or the other.
 *
 * SECURITY: there is no authentication or encryption; anyone who can reach the port can send packets.
 * Use on a trusted LAN. Networking is OFF unless the config file exists (see plat_netpad_load_config()).
 * Every field of every received packet is validated; a slot is bound to the first address that claims it
 * and stays bound until that player times out, so a second sender cannot take over a live slot (UDP
 * source addresses can be spoofed, so this stops accidents, not attackers).
 *
 * Wire format (24 bytes, big-endian / network byte order), see tools/netpad_send.py:
 *   0  "MUAP"   4  version (1)   5  player index (1..3)   6  sequence u16
 *   8  held buttons u32 (PlatButton bits, only the 12 defined ones)
 *   12 lstick x, y, rstick x, y as int8 (-127..127 = -1..1)
 *   16 flags u8 (bit0 = touching)   17 reserved (0)   18 touch x u16 (0..319)   20 touch y u16 (0..239)
 *   22 reserved u16 (0)
 * "down" is derived on the receiving side from changes in "held", so a lost datagram can drop a very
 * short press (pressed and released between two received packets). */

#include "platform/platform.h"

#define PLAT_MAX_PLAYERS      4
#define PLAT_NETPAD_PACKET    24
#define PLAT_NETPAD_VERSION   2       /* 2: multi-byte fields are big-endian (1 was little-endian) */
#define PLAT_NETPAD_TIMEOUT_MS 1000   /* no packet for this long => disconnected, input neutral */
#define PLAT_NETPAD_DEFAULT_PORT 4950

typedef enum { PLAT_NETPAD_OFF, PLAT_NETPAD_HOST, PLAT_NETPAD_CLIENT } PlatNetpadRole;

typedef struct {
    PlatNetpadRole role;
    uint16_t port;           /* HOST: port to listen on. CLIENT: host's port. */
    uint32_t host_ip;        /* CLIENT only: host address, host byte order */
    int      player;         /* CLIENT only: slot to claim, 1..3 (= player 2..4) */
} PlatNetpadConfig;

/* ---- packet encode/decode (pure; unit-tested) ---- */
typedef struct {
    int      player;         /* 1..3 */
    uint16_t seq;
    PlatInput input;         /* down is not carried; held, sticks and touch are */
} PlatNetpadPacket;

/* Writes PLAT_NETPAD_PACKET bytes. Sticks are clamped to -1..1; NaN is sent as 0. Returns false if
 * the player is out of range. */
bool plat_netpad_encode(const PlatNetpadPacket* p, uint8_t out[PLAT_NETPAD_PACKET]);
/* Returns false (and writes nothing useful) for any malformed packet: wrong length, magic, version,
 * player out of 1..3, undefined button bits, touch out of range, nonzero reserved bytes, stick -128. */
bool plat_netpad_decode(const uint8_t* data, size_t n, PlatNetpadPacket* out);

/* ---- configuration ---- */
/* Parses the text of netpad.cfg:
 *     role=host            (or client, or off)
 *     port=4950
 *     host=192.168.1.20    (client only, dotted IPv4)
 *     player=2             (client only, 2..4 as players are numbered on screen)
 * Blank lines and lines starting with # are ignored. Returns false (cfg untouched apart from defaults)
 * on any unknown key, bad value, or a role that lacks what it needs. */
bool plat_netpad_parse_config(const char* text, size_t n, PlatNetpadConfig* cfg);
/* Reads the save slot "netpad" (host: ./save_netpad.bin, 3DS: sdmc:/mua_save_netpad.bin) through plat_save_read and parses it. Returns false if absent or invalid
 * (and logs why when invalid); in that case networking stays off. */
bool plat_netpad_load_config(PlatNetpadConfig* cfg);

/* ---- runtime ---- */
bool plat_netpad_start(const PlatNetpadConfig* cfg);   /* opens the socket; false => stays off */
void plat_netpad_stop(void);
PlatNetpadRole plat_netpad_role(void);
/* Call once per frame. Receives (HOST) or sends `local` (CLIENT). `local` is player 1's state this
 * frame; now_ms is plat_time_ms(). */
void plat_netpad_update(const PlatInput* local, uint64_t now_ms);

/* Remote player state. connected is false until a valid packet arrives and again after the timeout;
 * a disconnected slot reads as neutral input. */
bool plat_netpad_get(int player, PlatInput* out);

/* The hook the game uses. While a lockstep session is installed (net/lockstep.h) it returns the agreed, delayed
 * inputs of all players, player 0 included. Otherwise: player 0 = plat_input_poll (call it once per frame; the 3DS clears "down"
 * on every scan), players 1..3 = plat_netpad_get. Anything else reads as neutral. Returns whether the
 * player is connected (always true for player 0). */
bool plat_input_poll_player(int player, PlatInput* out);

typedef struct {
    unsigned packets_ok, packets_bad, packets_wrong_source, packets_stale, packets_sent;
} PlatNetpadStats;
void plat_netpad_get_stats(PlatNetpadStats* out);

#endif
