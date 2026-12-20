#include "bench.h"

#include <inttypes.h>

const char *phase_name(int phase)
{
    switch (phase) {
    case PHASE_WRITE:
        return "WRITE";
    case PHASE_READ_HIT:
        return "READ_HIT";
    case PHASE_READ_MISS:
        return "READ_MISS";
    default:
        return "UNKNOWN";
    }
}

const char *stop_reason_name(int reason)
{
    switch (reason) {
    case STOP_SIGNAL:
        return "シグナル";
    case STOP_DURATION:
        return "実行時間到達";
    case STOP_DISK:
        return "空き容量不足";
    case STOP_IO:
        return "I/Oエラー";
    default:
        return "正常終了";
    }
}

static double mib(uint64_t bytes)
{
    return (double)bytes / (1024.0 * 1024.0);
}

static double mib_kb(uint64_t kb)
{
    return (double)kb / 1024.0;
}

void display_header(void)
{
    printf("=== cc.crash-disk: ストレージI/O / ページキャッシュ観察 ===\n");
    printf("隔離された検証環境で使用してください。\n");
    printf("設定: duration=%s  file=%d MiB  threads=%d  block=%d B\n",
           DURATION == 0 ? "unlimited" : "limited",
           FILE_SIZE_MB, THREADS, BLOCK_SIZE);
    if (DURATION == 0) {
        printf("実行時間: 無制限（Ctrl+C で停止）\n");
    } else {
        printf("実行時間: %d 秒\n", DURATION);
    }
    printf("ページキャッシュ指標はホスト全体の /proc/meminfo の値です。\n");
    printf("--------------------------------------------------------------\n");
    fflush(stdout);
}

void display_tick(int elapsed_sec, int duration_sec, int phase, const struct snapshot *prev,
                  const struct snapshot *cur, double interval_sec, const struct meminfo *mi,
                  uint64_t disk_free)
{
    uint64_t d_ops = cur->ops - prev->ops;
    uint64_t d_bytes = cur->bytes - prev->bytes;
    uint64_t d_read = cur->read_ops - prev->read_ops;
    uint64_t d_write = cur->write_ops - prev->write_ops;
    uint64_t d_lat = cur->lat_sum_ns - prev->lat_sum_ns;
    double iops = interval_sec > 0.0 ? (double)d_ops / interval_sec : 0.0;
    double thr = interval_sec > 0.0 ? mib(d_bytes) / interval_sec : 0.0;
    double lat_avg_us = d_ops > 0 ? ((double)d_lat / (double)d_ops) / 1000.0 : 0.0;
    double lat_min_us = (double)cur->lat_min_ns / 1000.0;
    double lat_max_us = (double)cur->lat_max_ns / 1000.0;
    double p99_us = (double)hist_percentile_ns(&cur->hist, cur->ops, 0.99) / 1000.0;
    int p99_sat = (cur->hist.overflow > 0 &&
                   hist_percentile_ns(&cur->hist, cur->ops, 0.99) >= (uint64_t)HIST_BINS * HIST_BIN_NS);

    if (duration_sec > 0) {
        printf("[%4ds / %ds] phase=%-9s  IOPS=%8.0f  (R:%" PRIu64 " W:%" PRIu64 ")\n",
               elapsed_sec, duration_sec, phase_name(phase), iops, d_read, d_write);
    } else {
        printf("[%4ds / inf] phase=%-9s  IOPS=%8.0f  (R:%" PRIu64 " W:%" PRIu64 ")\n",
               elapsed_sec, phase_name(phase), iops, d_read, d_write);
    }
    printf("  Throughput: %8.2f MiB/s\n", thr);
    if (p99_sat) {
        printf("  Latency:    avg %.1f us   min %.1f us   max %.1f us   p99~ >%.1f us\n",
               lat_avg_us, lat_min_us, lat_max_us, p99_us);
    } else {
        printf("  Latency:    avg %.1f us   min %.1f us   max %.1f us   p99~ %.1f us\n",
               lat_avg_us, lat_min_us, lat_max_us, p99_us);
    }
    printf("  Cached: %8.1f MiB   Dirty: %8.1f MiB   Writeback: %8.1f MiB   Avail: %8.1f MiB\n",
           mib_kb(mi->cached_kb), mib_kb(mi->dirty_kb), mib_kb(mi->writeback_kb),
           mib_kb(mi->mem_available_kb));
    printf("  Disk free: %.1f MiB\n", mib(disk_free));
    fflush(stdout);
}

void display_summary(int elapsed_sec, int reason, const struct snapshot *total,
                     const struct meminfo *mi_start, const struct meminfo *mi_end)
{
    double secs = elapsed_sec > 0 ? (double)elapsed_sec : 1.0;
    double iops = (double)total->ops / secs;
    double thr = mib(total->bytes) / secs;
    double lat_avg_us = total->ops > 0 ? ((double)total->lat_sum_ns / (double)total->ops) / 1000.0 : 0.0;
    double p99_us = (double)hist_percentile_ns(&total->hist, total->ops, 0.99) / 1000.0;

    printf("--------------------------------------------------------------\n");
    printf("終了理由: %s\n", stop_reason_name(reason));
    printf("経過時間: %d 秒\n", elapsed_sec);
    printf("総I/O:    %" PRIu64 "  (read %" PRIu64 " / write %" PRIu64 ")\n",
           total->ops, total->read_ops, total->write_ops);
    printf("平均IOPS: %.0f\n", iops);
    printf("平均スループット: %.2f MiB/s\n", thr);
    printf("レイテンシ: avg %.1f us  min %.1f us  max %.1f us  p99~ %.1f us\n",
           lat_avg_us,
           (double)total->lat_min_ns / 1000.0,
           (double)total->lat_max_ns / 1000.0,
           p99_us);
    printf("Cached:    %.1f -> %.1f MiB\n", mib_kb(mi_start->cached_kb), mib_kb(mi_end->cached_kb));
    printf("Dirty:     %.1f -> %.1f MiB\n", mib_kb(mi_start->dirty_kb), mib_kb(mi_end->dirty_kb));
    printf("Writeback: %.1f -> %.1f MiB\n", mib_kb(mi_start->writeback_kb), mib_kb(mi_end->writeback_kb));
    fflush(stdout);
}
