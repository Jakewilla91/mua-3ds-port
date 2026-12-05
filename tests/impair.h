#ifndef IMPAIR_H
#define IMPAIR_H
/* The network impairment model shared by the simulated links of the tests (simlink.c for session/lockstep,
 * netio_sim.c for netpad). Deterministic: every decision comes from one xorshift state. A feature that is switched
 * off draws NOTHING from the generator, so a test that only uses loss/dup/delay keeps its exact random sequence.
 *
 *   loss / dup / delay / jitter   independent per datagram (jitter reorders when the delay range is wide)
 *   burst loss                    two-state (Gilbert-Elliott): in the "bad" state datagrams are lost with
 *                                 burst_loss_permille; a wireless dropout, not a coin toss per packet
 *   reordering                    with reorder_permille a datagram is held back reorder_extra_ms (+ up to as much
 *                                 again), so later datagrams overtake it
 *   corruption / truncation       flip 1..3 random bits / cut to a shorter random length
 *   outages                       scheduled windows [from_ms, to_ms) in which the senders in sender_mask lose
 *                                 everything (one-way or both ways)
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IMPAIR_MAX_DGRAM  1500
#define IMPAIR_MAX_OUTAGES 4

typedef struct { uint64_t from_ms, to_ms; unsigned sender_mask; } ImpairOutage;

typedef struct {
    int  loss_permille, dup_permille, delay_min_ms, delay_max_ms;
    bool blackhole;
    int  burst_enter_permille, burst_leave_permille, burst_loss_permille;   /* burst_enter 0 = off */
    int  reorder_permille, reorder_extra_ms;
    int  corrupt_permille, truncate_permille;
    ImpairOutage outage[IMPAIR_MAX_OUTAGES];
    int  outages;
} ImpairParams;

typedef struct {
    bool bad;                                   /* Gilbert-Elliott state */
    unsigned sent, lost, lost_burst, lost_outage, duplicated, reordered, corrupted, truncated;
} ImpairState;

typedef struct {
    int      count;                             /* 0 = dropped, 1 = delivered, 2 = delivered twice */
    struct { int delay_ms; size_t len; uint8_t data[IMPAIR_MAX_DGRAM]; } d[2];
} ImpairOut;

uint32_t impair_rand(uint64_t* rng);
/* One datagram from sender index `sender` (0..31) at time now_ms. The legacy draws happen in the legacy order. */
void impair_apply(const ImpairParams* p, ImpairState* st, uint64_t* rng, unsigned sender, uint64_t now_ms,
                  const uint8_t* data, size_t n, ImpairOut* out);

#endif
