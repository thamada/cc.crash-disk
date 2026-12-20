#include "bench.h"

#include <string.h>

void stats_init(struct worker_stats *st)
{
    memset(st, 0, sizeof(*st));
    atomic_store(&st->lat_min_ns, UINT64_MAX);
}

static void hist_add(struct worker_stats *st, uint64_t lat_ns)
{
    uint64_t idx = lat_ns / HIST_BIN_NS;
    if (idx >= HIST_BINS) {
        atomic_fetch_add(&st->hist_overflow, 1);
    } else {
        atomic_fetch_add(&st->hist_bins[idx], 1);
    }
}

static void atomic_min_u64(_Atomic uint64_t *dst, uint64_t v)
{
    uint64_t cur = atomic_load(dst);
    while (v < cur) {
        if (atomic_compare_exchange_weak(dst, &cur, v)) {
            break;
        }
    }
}

static void atomic_max_u64(_Atomic uint64_t *dst, uint64_t v)
{
    uint64_t cur = atomic_load(dst);
    while (v > cur) {
        if (atomic_compare_exchange_weak(dst, &cur, v)) {
            break;
        }
    }
}

void stats_record(struct worker_stats *st, uint64_t lat_ns, uint64_t nbytes, int is_write)
{
    atomic_fetch_add(&st->ops, 1);
    atomic_fetch_add(&st->bytes, nbytes);
    atomic_fetch_add(&st->lat_sum_ns, lat_ns);
    if (is_write) {
        atomic_fetch_add(&st->write_ops, 1);
    } else {
        atomic_fetch_add(&st->read_ops, 1);
    }
    atomic_min_u64(&st->lat_min_ns, lat_ns);
    atomic_max_u64(&st->lat_max_ns, lat_ns);
    hist_add(st, lat_ns);
}

void stats_snapshot(const struct worker_stats *stats, int nthreads, struct snapshot *out)
{
    int i;
    int b;

    memset(out, 0, sizeof(*out));
    out->lat_min_ns = UINT64_MAX;

    for (i = 0; i < nthreads; i++) {
        const struct worker_stats *st = &stats[i];
        uint64_t mn;
        uint64_t mx;

        out->ops += atomic_load(&st->ops);
        out->bytes += atomic_load(&st->bytes);
        out->read_ops += atomic_load(&st->read_ops);
        out->write_ops += atomic_load(&st->write_ops);
        out->lat_sum_ns += atomic_load(&st->lat_sum_ns);
        mn = atomic_load(&st->lat_min_ns);
        mx = atomic_load(&st->lat_max_ns);
        if (mn < out->lat_min_ns) {
            out->lat_min_ns = mn;
        }
        if (mx > out->lat_max_ns) {
            out->lat_max_ns = mx;
        }
        for (b = 0; b < HIST_BINS; b++) {
            out->hist.bins[b] += atomic_load(&st->hist_bins[b]);
        }
        out->hist.overflow += atomic_load(&st->hist_overflow);
    }

    if (out->ops == 0) {
        out->lat_min_ns = 0;
        out->lat_max_ns = 0;
    }
}

uint64_t hist_percentile_ns(const struct hist *h, uint64_t total, double p)
{
    uint64_t target;
    uint64_t acc = 0;
    int i;

    if (total == 0) {
        return 0;
    }
    target = (uint64_t)((double)total * p);
    if (target == 0) {
        target = 1;
    }
    for (i = 0; i < HIST_BINS; i++) {
        acc += h->bins[i];
        if (acc >= target) {
            return (uint64_t)(i + 1) * HIST_BIN_NS;
        }
    }
    return (uint64_t)HIST_BINS * HIST_BIN_NS;
}
