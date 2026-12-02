#include "platform/netpad.h"
#include "platform/netio.h"
#include "net/lockstep.h"
#include <math.h>
#include <string.h>

#define BUTTON_MASK 0x0FFFu
#define MAX_RECV_PER_UPDATE 32

/* ------------------------------------------------------------------ packet */
/* The wire format is big-endian ("network byte order"). On a little-endian machine (the 3DS ARM11 and
 * x86 PCs) the multi-byte fields are swapped with __builtin_bswap16/32; on a big-endian machine they are
 * already in order. */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#  define WIRE16(v) __builtin_bswap16((uint16_t)(v))
#  define WIRE32(v) __builtin_bswap32((uint32_t)(v))
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#  define WIRE16(v) ((uint16_t)(v))
#  define WIRE32(v) ((uint32_t)(v))
#else
#  error "unknown byte order"
#endif

static void put16(uint8_t* p, uint16_t v) { uint16_t w = WIRE16(v); memcpy(p, &w, 2); }
static void put32(uint8_t* p, uint32_t v) { uint32_t w = WIRE32(v); memcpy(p, &w, 4); }
static uint16_t get16(const uint8_t* p) { uint16_t w; memcpy(&w, p, 2); return WIRE16(w); }
static uint32_t get32(const uint8_t* p) { uint32_t w; memcpy(&w, p, 4); return WIRE32(w); }

static int8_t stick_to_i8(float v)
{
    if (!(v == v)) return 0;                 /* NaN */
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return (int8_t)lrintf(v * 127.0f);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

bool plat_netpad_encode(const PlatNetpadPacket* p, uint8_t out[PLAT_NETPAD_PACKET])
{
    if (p->player < 1 || p->player >= PLAT_MAX_PLAYERS) return false;
    memset(out, 0, PLAT_NETPAD_PACKET);
    memcpy(out, "MUAP", 4);
    out[4] = PLAT_NETPAD_VERSION;
    out[5] = (uint8_t)p->player;
    put16(out + 6, p->seq);
    put32(out + 8, p->input.held & BUTTON_MASK);
    out[12] = (uint8_t)stick_to_i8(p->input.lstick_x);
    out[13] = (uint8_t)stick_to_i8(p->input.lstick_y);
    out[14] = (uint8_t)stick_to_i8(p->input.rstick_x);
    out[15] = (uint8_t)stick_to_i8(p->input.rstick_y);
    if (p->input.touch_down) {
        out[16] = 1;
        put16(out + 18, (uint16_t)clampi(p->input.touch_x, 0, 319));
        put16(out + 20, (uint16_t)clampi(p->input.touch_y, 0, 239));
    }
    return true;
}

bool plat_netpad_decode(const uint8_t* d, size_t n, PlatNetpadPacket* out)
{
    if (n != PLAT_NETPAD_PACKET || memcmp(d, "MUAP", 4) != 0 || d[4] != PLAT_NETPAD_VERSION) return false;
    if (d[5] < 1 || d[5] >= PLAT_MAX_PLAYERS) return false;
    uint32_t held = get32(d + 8);
    if (held & ~BUTTON_MASK) return false;
    for (int i = 12; i < 16; i++) if ((int8_t)d[i] == -128) return false;
    if (d[16] > 1 || d[17] != 0 || get16(d + 22) != 0) return false;
    uint16_t tx = get16(d + 18), ty = get16(d + 20);
    if (d[16] == 0) { if (tx || ty) return false; }
    else if (tx > 319 || ty > 239) return false;

    memset(out, 0, sizeof *out);
    out->player = d[5];
    out->seq = get16(d + 6);
    out->input.held = held;
    out->input.lstick_x = (int8_t)d[12] / 127.0f;
    out->input.lstick_y = (int8_t)d[13] / 127.0f;
    out->input.rstick_x = (int8_t)d[14] / 127.0f;
    out->input.rstick_y = (int8_t)d[15] / 127.0f;
    out->input.touch_down = d[16] == 1;
    out->input.touch_x = tx;
    out->input.touch_y = ty;
    return true;
}

/* ------------------------------------------------------------------ config */
static bool parse_uint(const char* s, size_t n, unsigned max, unsigned* out)
{
    if (n == 0 || n > 5) return false;
    unsigned v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (unsigned)(s[i] - '0');
    }
    if (v > max) return false;
    *out = v;
    return true;
}

static bool parse_ipv4(const char* s, size_t n, uint32_t* out)
{
    uint32_t ip = 0;
    size_t i = 0;
    for (int part = 0; part < 4; part++) {
        size_t start = i;
        while (i < n && s[i] != '.') i++;
        unsigned v;
        if (i - start > 3 || !parse_uint(s + start, i - start, 255, &v)) return false;
        ip = (ip << 8) | v;
        if (part < 3) { if (i >= n) return false; i++; }
    }
    if (i != n) return false;
    *out = ip;
    return true;
}

bool plat_netpad_parse_config(const char* text, size_t n, PlatNetpadConfig* cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->role = PLAT_NETPAD_OFF;
    cfg->port = PLAT_NETPAD_DEFAULT_PORT;
    bool have_host = false, have_player = false;
    size_t i = 0;
    while (i < n) {
        size_t ls = i;
        while (i < n && text[i] != '\n') i++;
        size_t le = i;
        if (i < n) i++;
        while (le > ls && (text[le - 1] == '\r' || text[le - 1] == ' ' || text[le - 1] == '\t')) le--;
        while (ls < le && (text[ls] == ' ' || text[ls] == '\t')) ls++;
        if (le - ls > 128) return false;
        if (ls == le || text[ls] == '#') continue;
        const char* eq = memchr(text + ls, '=', le - ls);
        if (!eq) return false;
        const char* key = text + ls;       size_t kl = (size_t)(eq - key);
        const char* val = eq + 1;          size_t vl = (size_t)(text + le - val);
        while (kl && (key[kl - 1] == ' ' || key[kl - 1] == '\t')) kl--;
        while (vl && (*val == ' ' || *val == '\t')) { val++; vl--; }
        unsigned v;
        if (kl == 4 && !memcmp(key, "role", 4)) {
            if (vl == 4 && !memcmp(val, "host", 4)) cfg->role = PLAT_NETPAD_HOST;
            else if (vl == 6 && !memcmp(val, "client", 6)) cfg->role = PLAT_NETPAD_CLIENT;
            else if (vl == 3 && !memcmp(val, "off", 3)) cfg->role = PLAT_NETPAD_OFF;
            else return false;
        } else if (kl == 4 && !memcmp(key, "port", 4)) {
            if (!parse_uint(val, vl, 65535, &v) || v == 0) return false;
            cfg->port = (uint16_t)v;
        } else if (kl == 4 && !memcmp(key, "host", 4)) {
            if (!parse_ipv4(val, vl, &cfg->host_ip) || cfg->host_ip == 0) return false;
            have_host = true;
        } else if (kl == 6 && !memcmp(key, "player", 6)) {
            if (!parse_uint(val, vl, 4, &v) || v < 2) return false;
            cfg->player = (int)v - 1;
            have_player = true;
        } else {
            return false;
        }
    }
    if (cfg->role == PLAT_NETPAD_CLIENT && !(have_host && have_player)) return false;
    return true;
}

bool plat_netpad_load_config(PlatNetpadConfig* cfg)
{
    char buf[1024];
    size_t n = 0;
    memset(cfg, 0, sizeof *cfg);
    if (!plat_save_read("netpad", buf, sizeof buf, &n)) return false;     /* absent: off, silently */
    if (n >= sizeof buf || !plat_netpad_parse_config(buf, n, cfg)) {
        plat_log("netpad: netpad.cfg is invalid; networking stays off");
        memset(cfg, 0, sizeof *cfg);
        return false;
    }
    return cfg->role != PLAT_NETPAD_OFF;
}

/* ------------------------------------------------------------------ runtime */
typedef struct {
    bool     connected;
    uint32_t ip;
    uint16_t port, last_seq;
    uint64_t last_ms;
    uint32_t prev_held, pending_down;
    PlatInput cur;
} Slot;

static struct {
    PlatNetpadRole role;
    PlatNetpadConfig cfg;
    int      sock;
    uint16_t seq;
    Slot     slots[PLAT_MAX_PLAYERS];
    PlatNetpadStats stats;
} g = { PLAT_NETPAD_OFF, { 0 }, -1, 0, { { 0 } }, { 0 } };

PlatNetpadRole plat_netpad_role(void) { return g.role; }

bool plat_netpad_start(const PlatNetpadConfig* cfg)
{
    plat_netpad_stop();
    if (cfg->role == PLAT_NETPAD_OFF) return false;
    if (cfg->port == 0) return false;
    if (cfg->role == PLAT_NETPAD_CLIENT && (cfg->host_ip == 0 || cfg->player < 1 || cfg->player >= PLAT_MAX_PLAYERS))
        return false;
    int s = plat_netio_open(cfg->role == PLAT_NETPAD_HOST ? cfg->port : 0);
    if (s < 0) { plat_log("netpad: could not open the network socket; networking stays off"); return false; }
    memset(&g, 0, sizeof g);
    g.cfg = *cfg;
    g.sock = s;
    g.role = cfg->role;
    plat_log("netpad: %s on port %u", cfg->role == PLAT_NETPAD_HOST ? "listening" : "sending", (unsigned)cfg->port);
    return true;
}

void plat_netpad_stop(void)
{
    if (g.sock >= 0) plat_netio_close(g.sock);
    memset(&g, 0, sizeof g);
    g.sock = -1;
    g.role = PLAT_NETPAD_OFF;
}

static void receive_all(uint64_t now_ms)
{
    for (int k = 0; k < MAX_RECV_PER_UPDATE; k++) {
        uint8_t buf[PLAT_NETPAD_PACKET + 8];
        uint32_t ip = 0; uint16_t port = 0;
        int r = plat_netio_recv(g.sock, buf, sizeof buf, &ip, &port);
        if (r <= 0) break;
        PlatNetpadPacket p;
        if (!plat_netpad_decode(buf, (size_t)r, &p)) { g.stats.packets_bad++; continue; }
        Slot* s = &g.slots[p.player];
        if (s->connected) {
            if (s->ip != ip || s->port != port) { g.stats.packets_wrong_source++; continue; }
            if ((int16_t)(uint16_t)(p.seq - s->last_seq) <= 0) { g.stats.packets_stale++; continue; }
        } else {
            memset(s, 0, sizeof *s);
            s->connected = true;
            s->ip = ip; s->port = port;
            plat_log("netpad: player %d connected", p.player + 1);
        }
        s->last_seq = p.seq;
        s->last_ms = now_ms;
        s->pending_down |= p.input.held & ~s->prev_held;
        s->prev_held = p.input.held;
        s->cur = p.input;
        g.stats.packets_ok++;
    }
}

void plat_netpad_update(const PlatInput* local, uint64_t now_ms)
{
    if (g.role == PLAT_NETPAD_HOST) {
        receive_all(now_ms);
        for (int i = 1; i < PLAT_MAX_PLAYERS; i++) {
            Slot* s = &g.slots[i];
            if (s->connected && now_ms - s->last_ms > PLAT_NETPAD_TIMEOUT_MS) {
                plat_log("netpad: player %d timed out", i + 1);
                memset(s, 0, sizeof *s);
            }
        }
    } else if (g.role == PLAT_NETPAD_CLIENT) {
        PlatNetpadPacket p;
        memset(&p, 0, sizeof p);
        p.player = g.cfg.player;
        p.seq = ++g.seq;
        p.input = *local;
        uint8_t buf[PLAT_NETPAD_PACKET];
        if (plat_netpad_encode(&p, buf) &&
            plat_netio_send(g.sock, g.cfg.host_ip, g.cfg.port, buf, sizeof buf) == (int)sizeof buf)
            g.stats.packets_sent++;
    }
}

bool plat_netpad_get(int player, PlatInput* out)
{
    memset(out, 0, sizeof *out);
    if (g.role != PLAT_NETPAD_HOST || player < 1 || player >= PLAT_MAX_PLAYERS) return false;
    Slot* s = &g.slots[player];
    if (!s->connected) return false;
    *out = s->cur;
    out->down = s->pending_down;
    s->pending_down = 0;
    return true;
}

bool plat_input_poll_player(int player, PlatInput* out)
{
    bool in_game = false;
    if (lockstep_installed_input(player, out, &in_game)) return in_game;   /* lockstep: agreed inputs for everyone */
    if (player == 0) { plat_input_poll(out); return true; }
    return plat_netpad_get(player, out);
}

void plat_netpad_get_stats(PlatNetpadStats* out) { *out = g.stats; }
