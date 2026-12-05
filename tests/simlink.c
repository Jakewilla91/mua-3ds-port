#include "simlink.h"
#include <stdlib.h>
#include <string.h>

uint32_t sim_rand(SimLink* l) { return impair_rand(&l->rng); }

void sim_init(SimLink* l, uint64_t seed)
{
    memset(l, 0, sizeof *l);
    l->rng = seed ? seed : 88172645463325252ull;
    l->record = (SimRecord*)calloc(SIM_RECORD, sizeof(SimRecord));
}

void sim_free(SimLink* l) { free(l->record); l->record = NULL; }

void sim_attach(SimLink* l, NetAddr addr, NetEndpoint* ep)
{
    for (int i = 0; i < SIM_MAX_EPS; i++) {
        if (l->eps[i].used && l->eps[i].addr.ip == addr.ip && l->eps[i].addr.port == addr.port) { l->eps[i].ep = ep; return; }
    }
    for (int i = 0; i < SIM_MAX_EPS; i++) {
        if (!l->eps[i].used) { l->eps[i].used = true; l->eps[i].addr = addr; l->eps[i].ep = ep; return; }
    }
}

static void enqueue(SimLink* l, const NetAddr* from, const NetAddr* to, const uint8_t* d, size_t n, int delay)
{
    for (int i = 0; i < SIM_QUEUE; i++) {
        SimFlight* f = &l->q[i];
        if (f->used) continue;
        f->used = true; f->at = l->now + (uint64_t)delay; f->order = l->order++;
        f->from = *from; f->to = *to; f->len = (uint16_t)n;
        memcpy(f->data, d, n);
        return;
    }
    l->queue_overflow++;
}

void sim_send(void* io_user, const NetAddr* to, const uint8_t* d, size_t n)
{
    SimPort* port = (SimPort*)io_user;
    SimLink* l = port->link;
    l->sent++;
    if (n > l->max_len) l->max_len = n;
    if (n > NET_MAX_DATAGRAM) { l->oversize++; return; }
    ImpairParams p = l->x;
    p.loss_permille = l->loss_permille; p.dup_permille = l->dup_permille;
    p.delay_min_ms = l->delay_min_ms; p.delay_max_ms = l->delay_max_ms; p.blackhole = l->blackhole;
    unsigned sender = 0;
    for (int i = 0; i < SIM_MAX_EPS; i++)
        if (l->eps[i].used && l->eps[i].addr.ip == port->self.ip && l->eps[i].addr.port == port->self.port) sender = (unsigned)i;
    ImpairOut o;
    impair_apply(&p, &l->ist, &l->rng, sender, l->now, d, n, &o);
    if (l->record && l->record_count < SIM_RECORD) {
        SimRecord* r = &l->record[l->record_count++];
        r->from = port->self; r->to = *to; r->len = (uint16_t)n; r->dropped = o.count == 0;
        memcpy(r->data, d, n);
    }
    if (o.count == 0) { l->dropped++; return; }
    if (o.count == 2) l->duplicated++;
    for (int k = 0; k < o.count; k++) enqueue(l, &port->self, to, o.d[k].data, o.d[k].len, o.d[k].delay_ms);
}

void sim_pump(SimLink* l)
{
    for (;;) {
        int best = -1;
        for (int i = 0; i < SIM_QUEUE; i++) {
            SimFlight* f = &l->q[i];
            if (!f->used || f->at > l->now) continue;
            if (best < 0 || f->at < l->q[best].at || (f->at == l->q[best].at && f->order < l->q[best].order)) best = i;
        }
        if (best < 0) return;
        SimFlight f = l->q[best];
        l->q[best].used = false;
        for (int i = 0; i < SIM_MAX_EPS; i++) {
            if (l->eps[i].used && l->eps[i].addr.ip == f.to.ip && l->eps[i].addr.port == f.to.port) {
                l->delivered++;
                net_receive(l->eps[i].ep, &f.from, f.data, f.len, l->now);
                break;
            }
        }
    }
}
