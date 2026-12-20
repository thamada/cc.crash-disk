#include "bench.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define HUD_INNER 76
#define HUD_BAR 24

#define C_BASE    "\033[0m\033[48;5;16m"
#define C_FRAME   "\033[38;5;51m"
#define C_TITLE   "\033[1m\033[38;5;201m"
#define C_LABEL   "\033[38;5;45m"
#define C_VALUE   "\033[1m\033[38;5;118m"
#define C_LIME    "\033[38;5;118m"
#define C_YELLOW  "\033[1m\033[38;5;226m"
#define C_ORANGE  "\033[38;5;208m"
#define C_PINK    "\033[38;5;199m"
#define C_MAGENTA "\033[38;5;201m"
#define C_WHITE   "\033[38;5;231m"
#define C_DIM     "\033[38;5;31m"
#define C_RED     "\033[1m\033[38;5;196m"
#define C_CYAN    "\033[38;5;51m"

static int g_tty;
static int g_live;
static int hud_cols;
static char g_tmp_path[256];
static char g_disk_name[64];
static unsigned g_nr_requests;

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

static void format_ratio_bar(char *bar, size_t barsz, uint64_t value, uint64_t cap)
{
    unsigned filled;
    unsigned i;
    unsigned width = QUEUE_BAR_WIDTH;

    if (barsz < (size_t)width + 1) {
        return;
    }
    if (cap == 0) {
        cap = 1;
    }
    filled = (unsigned)((value * width) / cap);
    if (value > 0 && filled == 0) {
        filled = 1;
    }
    if (filled > width) {
        filled = width;
    }
    for (i = 0; i < width; i++) {
        bar[i] = (i < filled) ? '#' : '-';
    }
    bar[width] = '\0';
}

static unsigned bar_filled(uint64_t value, uint64_t cap, unsigned width)
{
    unsigned filled;

    if (cap == 0) {
        cap = 1;
    }
    filled = (unsigned)((value * width) / cap);
    if (value > 0 && filled == 0) {
        filled = 1;
    }
    if (filled > width) {
        filled = width;
    }
    return filled;
}

static const char *trend_mark(uint64_t now, uint64_t prev)
{
    if (now > prev) {
        return "+";
    }
    if (now < prev) {
        return "-";
    }
    return "=";
}

static const char *trend_glyph(uint64_t now, uint64_t prev)
{
    if (now > prev) {
        return "^";
    }
    if (now < prev) {
        return "v";
    }
    return "=";
}

static const char *phase_color(int phase)
{
    switch (phase) {
    case PHASE_WRITE:
        return C_YELLOW;
    case PHASE_READ_HIT:
        return C_LIME;
    case PHASE_READ_MISS:
        return C_MAGENTA;
    default:
        return C_WHITE;
    }
}

static void emit_plain(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
}

static void hud_begin_line(void)
{
    fputs(C_BASE, stdout);
    fputs("\033[K", stdout);
    fputs(C_FRAME, stdout);
    fputs("|", stdout);
    hud_cols = 0;
}

static void hud_end_line(void)
{
    while (hud_cols < HUD_INNER) {
        fputc(' ', stdout);
        hud_cols++;
    }
    fputs(C_FRAME, stdout);
    fputs("|", stdout);
    fputs(C_BASE, stdout);
    fputc('\n', stdout);
}

static void hud_rule(const char *left, const char *right)
{
    int i;

    fputs(C_BASE, stdout);
    fputs("\033[K", stdout);
    fputs(C_FRAME, stdout);
    fputs(left, stdout);
    for (i = 0; i < HUD_INNER; i++) {
        fputc('=', stdout);
    }
    fputs(right, stdout);
    fputs(C_BASE, stdout);
    fputc('\n', stdout);
}

static void hud_puts(const char *color, const char *s)
{
    fputs(color, stdout);
    fputs(s, stdout);
    hud_cols += (int)strlen(s);
}

static void hud_printf(const char *color, const char *fmt, ...)
{
    char buf[192];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    hud_puts(color, buf);
}

static void neon_bar(unsigned filled, unsigned width, const char *on_color)
{
    unsigned i;

    hud_puts(C_DIM, "[");
    for (i = 0; i < width; i++) {
        if (i < filled) {
            hud_puts(on_color, "=");
        } else {
            hud_puts(C_DIM, ".");
        }
    }
    hud_puts(C_DIM, "]");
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
    printf("Queue バーは対象ディスクの inflight / nr_requests、Dirty/Writeback バーは vmstat のページ数です（ホスト全体）。\n");
    printf("--------------------------------------------------------------\n");
    fflush(stdout);
}

void display_begin(int tty, const char *tmp_path, const struct blkqueue *q)
{
    g_tty = tty;
    g_live = 0;
    snprintf(g_tmp_path, sizeof(g_tmp_path), "%s", tmp_path != NULL ? tmp_path : "");
    g_disk_name[0] = '\0';
    g_nr_requests = 0;
    if (q != NULL && q->available) {
        snprintf(g_disk_name, sizeof(g_disk_name), "%s", q->disk_name);
        g_nr_requests = q->nr_requests;
    } else {
        snprintf(g_disk_name, sizeof(g_disk_name), "n/a");
    }

    if (g_tty) {
        fputs("\033[?1049h\033[?25l", stdout);
        fputs(C_BASE, stdout);
        fputs("\033[H\033[2J", stdout);
        g_live = 1;
        fflush(stdout);
    } else {
        display_header();
        printf("一時ファイル: %s\n", g_tmp_path);
        printf("Queue 対象ディスク: %s  nr_requests=%u\n", g_disk_name, g_nr_requests);
        fflush(stdout);
    }
}

void display_end(void)
{
    if (g_tty && g_live) {
        fputs("\033[0m\033[?25h\033[?1049l", stdout);
        fflush(stdout);
        g_live = 0;
    }
}

void display_queue_bar(const struct blkqueue *q, int tty)
{
    char line[160];

    blkqueue_format_bar(q, line, sizeof(line));
    if (tty) {
        printf("\r\033[K%s", line);
    } else {
        printf("%s\n", line);
    }
    fflush(stdout);
}

void display_writeback_bars(const struct meminfo *mi, int tty)
{
    char dirty_bar[QUEUE_BAR_WIDTH + 1];
    char wb_bar[QUEUE_BAR_WIDTH + 1];
    uint64_t wb_cap;

    format_ratio_bar(dirty_bar, sizeof(dirty_bar), mi->nr_dirty, mi->nr_dirty_threshold);
    wb_cap = mi->nr_dirty_threshold / 10;
    if (wb_cap < 1) {
        wb_cap = 1;
    }
    if (mi->nr_writeback > wb_cap) {
        wb_cap = mi->nr_writeback;
    }
    format_ratio_bar(wb_bar, sizeof(wb_bar), mi->nr_writeback, wb_cap);

    if (tty) {
        printf("\n\033[KDirty     [%s] %llu/%llu pages %s",
               dirty_bar,
               (unsigned long long)mi->nr_dirty,
               (unsigned long long)mi->nr_dirty_threshold,
               trend_mark(mi->nr_dirty, mi->prev_nr_dirty));
        printf("\n\033[KWriteback [%s] %llu pages %s\033[2A",
               wb_bar,
               (unsigned long long)mi->nr_writeback,
               trend_mark(mi->nr_writeback, mi->prev_nr_writeback));
    } else {
        printf("Dirty     [%s] %llu/%llu pages %s\n",
               dirty_bar,
               (unsigned long long)mi->nr_dirty,
               (unsigned long long)mi->nr_dirty_threshold,
               trend_mark(mi->nr_dirty, mi->prev_nr_dirty));
        printf("Writeback [%s] %llu pages %s\n",
               wb_bar,
               (unsigned long long)mi->nr_writeback,
               trend_mark(mi->nr_writeback, mi->prev_nr_writeback));
    }
    fflush(stdout);
}

static void render_hud(int elapsed_sec, int duration_sec, int phase,
                       const struct snapshot *prev, const struct snapshot *cur,
                       double interval_sec, const struct meminfo *mi,
                       uint64_t disk_free, const struct blkqueue *q,
                       const struct live_knobs *knobs)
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
    uint64_t wb_cap;
    unsigned dirty_fill;
    unsigned wb_fill;
    unsigned q_fill = 0;
    unsigned q_peak = 0;
    unsigned q_cur = 0;
    unsigned q_cap = g_nr_requests;
    char tbuf[32];

    wb_cap = mi->nr_dirty_threshold / 10;
    if (wb_cap < 1) {
        wb_cap = 1;
    }
    if (mi->nr_writeback > wb_cap) {
        wb_cap = mi->nr_writeback;
    }
    dirty_fill = bar_filled(mi->nr_dirty, mi->nr_dirty_threshold, HUD_BAR);
    wb_fill = bar_filled(mi->nr_writeback, wb_cap, HUD_BAR);
    if (q != NULL && q->available) {
        q_peak = q->window_peak;
        q_cur = q->inflight;
        q_cap = q->nr_requests;
        q_fill = bar_filled(q_peak, q_cap, HUD_BAR);
    }

    if (duration_sec > 0) {
        snprintf(tbuf, sizeof(tbuf), "%4ds / %ds", elapsed_sec, duration_sec);
    } else {
        snprintf(tbuf, sizeof(tbuf), "%4ds / inf", elapsed_sec);
    }

    fputs("\033[H", stdout);

    hud_rule("+", "+");

    hud_begin_line();
    hud_printf(C_TITLE, "  * CC.CRASH-DISK");
    hud_printf(C_CYAN, "  //  STORAGE I/O  ::  PAGE CACHE MONITOR");
    hud_printf(C_DIM, "   LIVE");
    hud_end_line();

    hud_begin_line();
    hud_printf(C_ORANGE, "  >> ISOLATED LAB ONLY");
    hud_printf(C_YELLOW, "                      [ CTRL+C ABORT ]");
    hud_end_line();

    hud_rule("+", "+");

    hud_begin_line();
    hud_printf(C_LABEL, "  FILE ");
    hud_printf(C_WHITE, "%-28s", g_tmp_path);
    hud_printf(C_LABEL, " DISK ");
    hud_printf(C_VALUE, "%-8s", g_disk_name);
    hud_printf(C_LABEL, " QMAX ");
    hud_printf(C_CYAN, "%u", g_nr_requests);
    hud_end_line();

    hud_begin_line();
    hud_printf(C_LABEL, "  CFG  DUR ");
    hud_printf(C_VALUE, "%-10s", DURATION == 0 ? "unlimited" : "limited");
    hud_printf(C_LABEL, " SIZE ");
    hud_printf(C_VALUE, "%d MiB", FILE_SIZE_MB);
    hud_printf(C_LABEL, "  THR ");
    hud_printf(C_VALUE, "%d", THREADS);
    hud_printf(C_LABEL, "  BLK ");
    hud_printf(C_VALUE, "%d B", BLOCK_SIZE);
    hud_end_line();

    if (knobs != NULL) {
        int sel = knobs->selected;
        const char *lock_name = phase_lock_name(knobs->phase_lock);

        hud_begin_line();
        hud_puts(sel == KNOB_THR ? C_YELLOW : C_DIM, sel == KNOB_THR ? "  >" : "   ");
        hud_printf(sel == KNOB_THR ? C_YELLOW : C_VALUE, "THR   %-3d", knobs->active_threads);
        hud_printf(C_DIM, "                                      ^v SEL  <> ADJ");
        hud_end_line();

        hud_begin_line();
        hud_puts(sel == KNOB_GAP ? C_YELLOW : C_DIM, sel == KNOB_GAP ? "  >" : "   ");
        hud_printf(sel == KNOB_GAP ? C_YELLOW : C_VALUE, "GAP   %5uus", knobs->gap_us);
        hud_end_line();

        hud_begin_line();
        hud_puts(sel == KNOB_LOCK ? C_YELLOW : C_DIM, sel == KNOB_LOCK ? "  >" : "   ");
        hud_printf(sel == KNOB_LOCK ? C_YELLOW : C_VALUE, "LOCK  %-9s", lock_name);
        hud_end_line();
    } else {
        hud_begin_line();
        hud_end_line();
        hud_begin_line();
        hud_end_line();
        hud_begin_line();
        hud_end_line();
    }

    hud_rule("+", "+");

    hud_begin_line();
    hud_printf(C_LABEL, "  T+ ");
    hud_printf(C_YELLOW, "%s", tbuf);
    hud_printf(C_LABEL, "          PHASE ");
    hud_printf(phase_color(phase), "> %-9s", phase_name(phase));
    hud_printf(C_DIM, "     HOST TELEMETRY");
    hud_end_line();

    hud_begin_line();
    hud_end_line();

    hud_begin_line();
    hud_printf(C_LABEL, "  IOPS        ");
    hud_printf(C_VALUE, "%8.0f", iops);
    hud_printf(C_CYAN, "      R ");
    hud_printf(C_WHITE, "%-8" PRIu64, d_read);
    hud_printf(C_PINK, "   W ");
    hud_printf(C_WHITE, "%-8" PRIu64, d_write);
    hud_end_line();

    hud_begin_line();
    hud_printf(C_LABEL, "  THROUGHPUT  ");
    hud_printf(C_VALUE, "%8.2f MiB/s", thr);
    hud_end_line();

    hud_begin_line();
    hud_printf(C_LABEL, "  LATENCY     ");
    hud_printf(C_LIME, "AVG %7.1f us", lat_avg_us);
    hud_printf(C_CYAN, "   MIN %6.1f", lat_min_us);
    hud_printf(C_ORANGE, "   MAX %8.1f", lat_max_us);
    if (p99_sat) {
        hud_printf(C_MAGENTA, "   P99 >%.1f", p99_us);
    } else {
        hud_printf(C_MAGENTA, "   P99 %6.1f", p99_us);
    }
    hud_end_line();

    hud_rule("+", "+");

    hud_begin_line();
    hud_printf(C_LABEL, "  CACHED ");
    hud_printf(C_VALUE, "%8.1f MiB", mib_kb(mi->cached_kb));
    hud_printf(C_PINK, "   DIRTY ");
    hud_printf(C_WHITE, "%6.1f", mib_kb(mi->dirty_kb));
    hud_printf(C_ORANGE, "   WB ");
    hud_printf(C_WHITE, "%5.1f", mib_kb(mi->writeback_kb));
    hud_printf(C_CYAN, "   AVAIL ");
    hud_printf(C_WHITE, "%7.1f", mib_kb(mi->mem_available_kb));
    hud_end_line();

    hud_begin_line();
    hud_end_line();

    hud_begin_line();
    hud_printf(C_PINK, "  DIRTY     ");
    neon_bar(dirty_fill, HUD_BAR, C_PINK);
    hud_printf(C_WHITE, "  %llu/%llu ",
               (unsigned long long)mi->nr_dirty,
               (unsigned long long)mi->nr_dirty_threshold);
    hud_printf(C_YELLOW, "%s", trend_glyph(mi->nr_dirty, mi->prev_nr_dirty));
    hud_end_line();

    hud_begin_line();
    hud_printf(C_ORANGE, "  WRITEBACK ");
    neon_bar(wb_fill, HUD_BAR, C_ORANGE);
    hud_printf(C_WHITE, "  %llu pages ", (unsigned long long)mi->nr_writeback);
    hud_printf(C_YELLOW, "%s", trend_glyph(mi->nr_writeback, mi->prev_nr_writeback));
    hud_end_line();

    hud_begin_line();
    hud_printf(C_CYAN, "  QUEUE     ");
    neon_bar(q_fill, HUD_BAR, C_CYAN);
    hud_printf(C_WHITE, "  cur %3u  peak %3u/%u ", q_cur, q_peak, q_cap);
    if (q != NULL && q->available && q->samples > 1) {
        hud_printf(C_YELLOW, "%s", trend_glyph(q->window_peak, q->prev_inflight));
    } else {
        hud_printf(C_YELLOW, "=");
    }
    hud_end_line();

    hud_begin_line();
    hud_end_line();

    hud_begin_line();
    hud_printf(C_LABEL, "  DISK FREE  ");
    hud_printf(C_VALUE, "%.1f MiB", mib(disk_free));
    hud_printf(C_DIM, "     CACHE/DIRTY/WB = HOST-WIDE");
    hud_end_line();

    hud_rule("+", "+");
    fputs("\033[J", stdout);
    fflush(stdout);
}

void display_frame(int elapsed_sec, int duration_sec, int phase, const struct snapshot *prev,
                   const struct snapshot *cur, double interval_sec, const struct meminfo *mi,
                   uint64_t disk_free, const struct blkqueue *q, int stats_updated,
                   const struct live_knobs *knobs)
{
    uint64_t d_ops;
    uint64_t d_bytes;
    uint64_t d_read;
    uint64_t d_write;
    uint64_t d_lat;
    double iops;
    double thr;
    double lat_avg_us;
    double lat_min_us;
    double lat_max_us;
    double p99_us;
    int p99_sat;
    char dirty_bar[QUEUE_BAR_WIDTH + 1];
    char wb_bar[QUEUE_BAR_WIDTH + 1];
    char queue_line[160];
    uint64_t wb_cap;

    if (g_tty && g_live) {
        render_hud(elapsed_sec, duration_sec, phase, prev, cur, interval_sec, mi, disk_free, q, knobs);
        return;
    }

    (void)knobs;
    if (!stats_updated) {
        return;
    }

    d_ops = cur->ops - prev->ops;
    d_bytes = cur->bytes - prev->bytes;
    d_read = cur->read_ops - prev->read_ops;
    d_write = cur->write_ops - prev->write_ops;
    d_lat = cur->lat_sum_ns - prev->lat_sum_ns;
    iops = interval_sec > 0.0 ? (double)d_ops / interval_sec : 0.0;
    thr = interval_sec > 0.0 ? mib(d_bytes) / interval_sec : 0.0;
    lat_avg_us = d_ops > 0 ? ((double)d_lat / (double)d_ops) / 1000.0 : 0.0;
    lat_min_us = (double)cur->lat_min_ns / 1000.0;
    lat_max_us = (double)cur->lat_max_ns / 1000.0;
    p99_us = (double)hist_percentile_ns(&cur->hist, cur->ops, 0.99) / 1000.0;
    p99_sat = (cur->hist.overflow > 0 &&
               hist_percentile_ns(&cur->hist, cur->ops, 0.99) >= (uint64_t)HIST_BINS * HIST_BIN_NS);

    format_ratio_bar(dirty_bar, sizeof(dirty_bar), mi->nr_dirty, mi->nr_dirty_threshold);
    wb_cap = mi->nr_dirty_threshold / 10;
    if (wb_cap < 1) {
        wb_cap = 1;
    }
    if (mi->nr_writeback > wb_cap) {
        wb_cap = mi->nr_writeback;
    }
    format_ratio_bar(wb_bar, sizeof(wb_bar), mi->nr_writeback, wb_cap);
    if (q != NULL) {
        blkqueue_format_bar(q, queue_line, sizeof(queue_line));
    } else {
        snprintf(queue_line, sizeof(queue_line), "Queue: n/a");
    }

    printf("[%4ds / %s] phase=%-9s\n",
           elapsed_sec, duration_sec > 0 ? "lim" : "inf", phase_name(phase));
    emit_plain("  IOPS       %8.0f     R %-8" PRIu64 "  W %-8" PRIu64, iops, d_read, d_write);
    emit_plain("  スループット  %8.2f MiB/s", thr);
    if (p99_sat) {
        emit_plain("  レイテンシ    avg %.1f us   min %.1f us   max %.1f us   p99~ >%.1f us",
                   lat_avg_us, lat_min_us, lat_max_us, p99_us);
    } else {
        emit_plain("  レイテンシ    avg %.1f us   min %.1f us   max %.1f us   p99~ %.1f us",
                   lat_avg_us, lat_min_us, lat_max_us, p99_us);
    }
    emit_plain("  Cached   %8.1f MiB    Dirty %8.1f MiB    Writeback %8.1f MiB    Avail %8.1f MiB",
               mib_kb(mi->cached_kb), mib_kb(mi->dirty_kb), mib_kb(mi->writeback_kb),
               mib_kb(mi->mem_available_kb));
    emit_plain("Dirty     [%s] %llu/%llu pages %s",
               dirty_bar,
               (unsigned long long)mi->nr_dirty,
               (unsigned long long)mi->nr_dirty_threshold,
               trend_mark(mi->nr_dirty, mi->prev_nr_dirty));
    emit_plain("Writeback [%s] %llu pages %s",
               wb_bar,
               (unsigned long long)mi->nr_writeback,
               trend_mark(mi->nr_writeback, mi->prev_nr_writeback));
    emit_plain("%s", queue_line);
    emit_plain("  Disk free  %.1f MiB", mib(disk_free));
    fflush(stdout);
}

void display_tick(int elapsed_sec, int duration_sec, int phase, const struct snapshot *prev,
                  const struct snapshot *cur, double interval_sec, const struct meminfo *mi,
                  uint64_t disk_free, const struct blkqueue *q, const struct live_knobs *knobs)
{
    display_frame(elapsed_sec, duration_sec, phase, prev, cur, interval_sec, mi, disk_free, q, 1, knobs);
}

void display_summary(int elapsed_sec, int reason, const struct snapshot *total,
                     const struct meminfo *mi_start, const struct meminfo *mi_end,
                     const struct blkqueue *q)
{
    double secs = elapsed_sec > 0 ? (double)elapsed_sec : 1.0;
    double iops = (double)total->ops / secs;
    double thr = mib(total->bytes) / secs;
    double lat_avg_us = total->ops > 0 ? ((double)total->lat_sum_ns / (double)total->ops) / 1000.0 : 0.0;
    double p99_us = (double)hist_percentile_ns(&total->hist, total->ops, 0.99) / 1000.0;

    if (g_tty) {
        printf("%s%s+============================================================================+%s\n",
               C_BASE, C_FRAME, "\033[0m");
        printf("%s%s|%s  * RUN COMPLETE                                                            %s|%s\n",
               C_BASE, C_FRAME, C_TITLE, C_FRAME, "\033[0m");
        printf("%s%s+============================================================================+%s\n",
               C_BASE, C_FRAME, "\033[0m");
        printf("%s終了理由:%s %s%s%s\n", C_LABEL, "\033[0m", C_YELLOW, stop_reason_name(reason), "\033[0m");
        printf("%s経過時間:%s %s%d 秒%s\n", C_LABEL, "\033[0m", C_VALUE, elapsed_sec, "\033[0m");
        printf("%s総I/O:%s    %s%" PRIu64 "%s  (read %" PRIu64 " / write %" PRIu64 ")\n",
               C_LABEL, "\033[0m", C_VALUE, total->ops, "\033[0m", total->read_ops, total->write_ops);
        printf("%s平均IOPS:%s %s%.0f%s\n", C_LABEL, "\033[0m", C_VALUE, iops, "\033[0m");
        printf("%s平均スループット:%s %s%.2f MiB/s%s\n", C_LABEL, "\033[0m", C_VALUE, thr, "\033[0m");
        printf("%sレイテンシ:%s avg %.1f us  min %.1f us  max %.1f us  p99~ %.1f us\n",
               C_MAGENTA, "\033[0m",
               lat_avg_us,
               (double)total->lat_min_ns / 1000.0,
               (double)total->lat_max_ns / 1000.0,
               p99_us);
        printf("%sCached:%s    %.1f -> %.1f MiB\n", C_LIME, "\033[0m",
               mib_kb(mi_start->cached_kb), mib_kb(mi_end->cached_kb));
        printf("%sDirty:%s     %.1f -> %.1f MiB\n", C_PINK, "\033[0m",
               mib_kb(mi_start->dirty_kb), mib_kb(mi_end->dirty_kb));
        printf("%sWriteback:%s %.1f -> %.1f MiB\n", C_ORANGE, "\033[0m",
               mib_kb(mi_start->writeback_kb), mib_kb(mi_end->writeback_kb));
        if (q != NULL && q->available && q->samples > 0) {
            printf("%sQueue %s:%s inflight min %u  max %u  last %u / %u\n",
                   C_CYAN, q->disk_name, "\033[0m",
                   q->min_inflight, q->max_inflight, q->inflight, q->nr_requests);
        } else {
            printf("%sQueue:%s n/a\n", C_CYAN, "\033[0m");
        }
        fflush(stdout);
        return;
    }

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
    if (q != NULL && q->available && q->samples > 0) {
        printf("Queue %s: inflight min %u  max %u  last %u / %u\n",
               q->disk_name, q->min_inflight, q->max_inflight, q->inflight, q->nr_requests);
    } else {
        printf("Queue: n/a\n");
    }
    fflush(stdout);
}
