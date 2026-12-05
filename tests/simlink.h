#ifndef SIMLINK_H
#define SIMLINK_H

/* Deterministic simulated network for testing the net layer: loss, duplication, delay and jitter (which
 * reorders), a blackhole switch, burst loss, deliberate reordering, corruption, truncation and scheduled outages
 * (impair.h), and a record of everything sent. Time is driven by the caller. */

#include "net/session.h"
#include "impair.h"

#define SIM_MAX_EPS    4
#define SIM_QUEUE      2048
#define SIM_RECORD     4096

typedef struct {
    uint64_t at;
    uint32_t order;
    NetAddr  from, to;
    uint16_t len;
    uint8_t  data[NET_MAX_DATAGRAM + 8];
    bool     used;
} SimFlight;

typedef struct {
    NetAddr from, to;
    uint16_t len;
    bool dropped;
    uint8_t data[NET_MAX_DATAGRAM + 8];
} SimRecord;

typedef struct {
    uint64_t rng;
    uint64_t now;
    int      loss_permille, dup_permille;
    int      delay_min_ms, delay_max_ms;
    bool     blackhole;
    ImpairParams x;                    /* burst loss, reordering, corruption, truncation, outages (impair.h); the five fields above
                                        * are the legacy ones and win over the same fields inside x */
    ImpairState  ist;
    struct { NetAddr addr; NetEndpoint* ep; bool used; } eps[SIM_MAX_EPS];
    SimFlight q[SIM_QUEUE];
    uint32_t  order;
    SimRecord* record;                 /* SIM_RECORD entries, allocated by sim_init */
    int      record_count;
    unsigned sent, dropped, duplicated, delivered, oversize, queue_overflow;
    size_t   max_len;
} SimLink;

typedef struct { SimLink* link; NetAddr self; } SimPort;

void sim_init(SimLink* l, uint64_t seed);
void sim_free(SimLink* l);
void sim_attach(SimLink* l, NetAddr addr, NetEndpoint* ep);
void sim_send(void* io_user, const NetAddr* to, const uint8_t* d, size_t n);   /* NetSendFn; io_user = SimPort* */
void sim_pump(SimLink* l);                                                      /* deliver everything due at l->now */
uint32_t sim_rand(SimLink* l);

#endif
