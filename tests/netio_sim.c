#include "netio_sim.h"
#include "platform/netio.h"
#include <string.h>

#define NSIM_SOCKS 8
#define NSIM_QUEUE 1024

typedef struct { bool used; uint32_t ip; uint16_t port; } Sock;
typedef struct {
    bool used, mutated;
    uint64_t at; uint32_t order;
    int to_sock; uint32_t from_ip; uint16_t from_port;
    size_t len; uint8_t data[IMPAIR_MAX_DGRAM];
} Flight;

static Sock g_sock[NSIM_SOCKS];
static Flight g_q[NSIM_QUEUE];
static ImpairParams g_p;
static ImpairState g_st;
static uint64_t g_rng, g_now;
static uint32_t g_next_ip = 0x0A000001u, g_order;
static uint16_t g_next_port = 40000;
static unsigned g_delivered;
static NsimHook g_hook;
static void* g_hook_user;

void nsim_reset(uint64_t seed)
{
    memset(g_sock, 0, sizeof g_sock);
    memset(g_q, 0, sizeof g_q);
    memset(&g_p, 0, sizeof g_p);
    memset(&g_st, 0, sizeof g_st);
    g_rng = seed ? seed : 88172645463325252ull;
    g_now = 0; g_order = 0; g_next_port = 40000; g_delivered = 0; g_next_ip = 0x0A000001u;
    g_hook = NULL; g_hook_user = NULL;
}
ImpairParams* nsim_params(void) { return &g_p; }
const ImpairState* nsim_state(void) { return &g_st; }
void nsim_set_time(uint64_t now_ms) { g_now = now_ms; }
void nsim_set_next_ip(uint32_t ip) { g_next_ip = ip; }
unsigned nsim_delivered(void) { return g_delivered; }
void nsim_set_hook(NsimHook fn, void* user) { g_hook = fn; g_hook_user = user; }
unsigned nsim_in_flight(void) { unsigned n = 0; for (int i = 0; i < NSIM_QUEUE; i++) n += g_q[i].used; return n; }

int plat_netio_open(uint16_t port)
{
    for (int i = 0; i < NSIM_SOCKS; i++)
        if (g_sock[i].used && port != 0 && g_sock[i].port == port && g_sock[i].ip == g_next_ip) return -1;   /* address in use */
    for (int i = 0; i < NSIM_SOCKS; i++) {
        if (g_sock[i].used) continue;
        g_sock[i].used = true; g_sock[i].ip = g_next_ip; g_sock[i].port = port ? port : g_next_port++;
        return i;
    }
    return -1;
}

static bool valid(int s) { return s >= 0 && s < NSIM_SOCKS && g_sock[s].used; }

uint16_t plat_netio_local_port(int sock) { return valid(sock) ? g_sock[sock].port : 0; }

int plat_netio_send(int sock, uint32_t ip, uint16_t port, const void* data, size_t n)
{
    if (!valid(sock) || (!data && n)) return -1;
    if (n > IMPAIR_MAX_DGRAM) return -1;
    int dest = -1;
    for (int i = 0; i < NSIM_SOCKS; i++) if (g_sock[i].used && g_sock[i].ip == ip && g_sock[i].port == port) dest = i;
    ImpairOut o;
    impair_apply(&g_p, &g_st, &g_rng, (unsigned)sock, g_now, (const uint8_t*)data, n, &o);
    if (dest < 0) return (int)n;                                   /* nobody there: UDP does not tell the sender */
    for (int k = 0; k < o.count; k++) {
        for (int i = 0; i < NSIM_QUEUE; i++) {
            Flight* f = &g_q[i];
            if (f->used) continue;
            f->used = true; f->at = g_now + (uint64_t)o.d[k].delay_ms; f->order = g_order++;
            f->to_sock = dest; f->from_ip = g_sock[sock].ip; f->from_port = g_sock[sock].port;
            f->len = o.d[k].len; memcpy(f->data, o.d[k].data, f->len);
            f->mutated = f->len != n || memcmp(o.d[k].data, data, n) != 0;
            break;
        }
    }
    return (int)n;
}

int plat_netio_recv(int sock, void* dst, size_t cap, uint32_t* from_ip, uint16_t* from_port)
{
    if (!valid(sock)) return -1;
    int best = -1;
    for (int i = 0; i < NSIM_QUEUE; i++) {
        Flight* f = &g_q[i];
        if (!f->used || f->to_sock != sock || f->at > g_now) continue;
        if (best < 0 || f->at < g_q[best].at || (f->at == g_q[best].at && f->order < g_q[best].order)) best = i;
    }
    if (best < 0) return 0;
    Flight* f = &g_q[best];
    size_t n = f->len < cap ? f->len : cap;
    if (n) memcpy(dst, f->data, n);
    if (from_ip) *from_ip = f->from_ip;
    if (from_port) *from_port = f->from_port;
    g_delivered++;
    if (g_hook) g_hook(f->data, f->len, f->mutated, g_hook_user);
    f->used = false;
    return n ? (int)n : 0;
}

void plat_netio_close(int sock) { if (valid(sock)) g_sock[sock].used = false; }
void plat_netio_shutdown(void) { for (int i = 0; i < NSIM_SOCKS; i++) g_sock[i].used = false; }
