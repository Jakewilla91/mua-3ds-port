#include "impair.h"
#include <string.h>

uint32_t impair_rand(uint64_t* r)
{
    *r ^= *r << 13; *r ^= *r >> 7; *r ^= *r << 17;
    return (uint32_t)(*r >> 16);
}

static int delay_of(const ImpairParams* p, uint64_t* rng)
{
    int d = p->delay_min_ms;
    if (p->delay_max_ms > p->delay_min_ms) d += (int)(impair_rand(rng) % (uint32_t)(p->delay_max_ms - p->delay_min_ms + 1));
    return d;
}

static void mutate(const ImpairParams* p, ImpairState* st, uint64_t* rng, uint8_t* data, size_t* len)
{
    if (p->truncate_permille > 0 && *len > 1 && (int)(impair_rand(rng) % 1000) < p->truncate_permille) {
        *len = 1 + impair_rand(rng) % (uint32_t)(*len - 1);
        st->truncated++;
    }
    if (p->corrupt_permille > 0 && *len > 0 && (int)(impair_rand(rng) % 1000) < p->corrupt_permille) {
        int flips = 1 + (int)(impair_rand(rng) % 3);
        for (int i = 0; i < flips; i++) data[impair_rand(rng) % (uint32_t)*len] ^= (uint8_t)(1u << (impair_rand(rng) % 8));
        st->corrupted++;
    }
}

static void deliver(const ImpairParams* p, ImpairState* st, uint64_t* rng, const uint8_t* data, size_t n, ImpairOut* out)
{
    int k = out->count++;
    out->d[k].delay_ms = delay_of(p, rng);
    if (p->reorder_permille > 0 && p->reorder_extra_ms > 0 && (int)(impair_rand(rng) % 1000) < p->reorder_permille) {
        out->d[k].delay_ms += p->reorder_extra_ms + (int)(impair_rand(rng) % (uint32_t)(p->reorder_extra_ms + 1));
        st->reordered++;
    }
    out->d[k].len = n;
    memcpy(out->d[k].data, data, n);
    mutate(p, st, rng, out->d[k].data, &out->d[k].len);
}

void impair_apply(const ImpairParams* p, ImpairState* st, uint64_t* rng, unsigned sender, uint64_t now_ms,
                  const uint8_t* data, size_t n, ImpairOut* out)
{
    out->count = 0;
    st->sent++;
    if (n > IMPAIR_MAX_DGRAM) { st->lost++; return; }
    bool drop = p->blackhole || (int)(impair_rand(rng) % 1000) < p->loss_permille;          /* legacy draw, always */
    if (drop) { st->lost++; return; }
    for (int i = 0; i < p->outages; i++)
        if (now_ms >= p->outage[i].from_ms && now_ms < p->outage[i].to_ms && (p->outage[i].sender_mask >> sender & 1u)) {
            st->lost_outage++; return;
        }
    if (p->burst_enter_permille > 0) {
        int roll = (int)(impair_rand(rng) % 1000);
        st->bad = st->bad ? roll >= p->burst_leave_permille : roll < p->burst_enter_permille;
        if (st->bad && (int)(impair_rand(rng) % 1000) < p->burst_loss_permille) { st->lost_burst++; return; }
    }
    deliver(p, st, rng, data, n, out);
    if ((int)(impair_rand(rng) % 1000) < p->dup_permille) { st->duplicated++; deliver(p, st, rng, data, n, out); }   /* legacy draw, always */
}
