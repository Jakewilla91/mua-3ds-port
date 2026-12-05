#ifndef NETIO_SIM_H
#define NETIO_SIM_H
/* An in-memory implementation of platform/netio.h on a simulated network with VIRTUAL time, for testing netpad under
 * packet loss, reordering, duplication, corruption and outages (impair.h). Link it instead of netio_host.c.
 * A socket belongs to the "machine" whose address was set with nsim_set_next_ip() before plat_netio_open(). */
#include "impair.h"

void nsim_reset(uint64_t seed);                       /* closes everything, clears counters and parameters */
ImpairParams* nsim_params(void);
const ImpairState* nsim_state(void);
void nsim_set_time(uint64_t now_ms);                  /* virtual clock; datagrams become receivable when it passes their delay */
void nsim_set_next_ip(uint32_t ip);
unsigned nsim_delivered(void);                        /* datagrams handed out by plat_netio_recv */
unsigned nsim_in_flight(void);

/* Called for every datagram plat_netio_recv hands out; mutated = corrupted or truncated on the way. */
typedef void (*NsimHook)(const uint8_t* data, size_t n, bool mutated, void* user);
void nsim_set_hook(NsimHook fn, void* user);

#endif
