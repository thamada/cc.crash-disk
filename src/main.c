#include "bench.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if FILE_SIZE_MB < FILE_SIZE_MB_MIN || FILE_SIZE_MB > FILE_SIZE_MB_MAX
#error "FILE_SIZE_MB is out of allowed range"
#endif
#if THREADS < THREADS_MIN || THREADS > THREADS_MAX
#error "THREADS is out of allowed range"
#endif
#if BLOCK_SIZE < BLOCK_SIZE_MIN || BLOCK_SIZE > BLOCK_SIZE_MAX
#error "BLOCK_SIZE is out of allowed range"
#endif
#if (BLOCK_SIZE & (BLOCK_SIZE - 1)) != 0
#error "BLOCK_SIZE must be a power of two"
#endif
#if DURATION < 0 || DURATION > DURATION_MAX
#error "DURATION is out of allowed range"
#endif
#if (FILE_SIZE_BYTES % BLOCK_SIZE) != 0
#error "FILE_SIZE_MB must be a multiple of BLOCK_SIZE"
#endif
#if (FILE_SIZE_BYTES / BLOCK_SIZE) < THREADS
#error "file is too small for the requested thread count"
#endif

static char g_tmp_path[] = "/tmp/cc-crash-disk-XXXXXX";
static int g_tmp_fd = -1;
static int g_tmp_created = 0;

static void cleanup_tmp(void)
{
    if (g_tmp_fd >= 0) {
        close(g_tmp_fd);
        g_tmp_fd = -1;
    }
    if (g_tmp_created) {
        unlink(g_tmp_path);
        g_tmp_created = 0;
    }
}

static void on_signal(int sig)
{
    (void)sig;
    g_signal_stop = 1;
}

static int install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, NULL) != 0) {
        return -1;
    }
    if (sigaction(SIGTERM, &sa, NULL) != 0) {
        return -1;
    }
    return 0;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int create_temp_file(uint64_t size)
{
    int fd;

    fd = mkstemp(g_tmp_path);
    if (fd < 0) {
        perror("mkstemp");
        return -1;
    }
    g_tmp_fd = fd;
    g_tmp_created = 1;

    if (ftruncate(fd, (off_t)size) != 0) {
        perror("ftruncate");
        return -1;
    }
    if (posix_fallocate(fd, 0, (off_t)size) != 0) {
        /* fallocate が使えない環境では ftruncate 済み領域へ書き込む */
    }
    return 0;
}

static void assign_ranges(struct worker *workers, int nthreads, uint64_t file_size, size_t block)
{
    uint64_t total_blocks = file_size / (uint64_t)block;
    uint64_t base = total_blocks / (uint64_t)nthreads;
    uint64_t rem = total_blocks % (uint64_t)nthreads;
    uint64_t cursor = 0;
    int i;

    for (i = 0; i < nthreads; i++) {
        uint64_t n = base + (i < (int)rem ? 1 : 0);
        workers[i].id = i;
        workers[i].start = (off_t)(cursor * (uint64_t)block);
        cursor += n;
        workers[i].end = (off_t)(cursor * (uint64_t)block);
    }
}

int main(void)
{
    struct worker_stats *stats = NULL;
    struct worker *workers = NULL;
    pthread_t *tids = NULL;
    struct shared sh;
    struct snapshot prev;
    struct snapshot cur;
    struct meminfo mi_start;
    struct meminfo mi_now;
    struct meminfo mi_end;
    struct blkqueue queue;
    uint64_t need_free;
    uint64_t disk_free = 0;
    uint64_t t_start_ms;
    uint64_t t_last_ms;
    int started = 0;
    int i;
    int rc = 0;
    int elapsed_sec = 0;
    int tty = isatty(STDOUT_FILENO);
    int display_started = 0;

    if (atexit(cleanup_tmp) != 0) {
        fprintf(stderr, "atexit の登録に失敗しました\n");
        return 1;
    }
    if (atexit(display_end) != 0) {
        fprintf(stderr, "atexit の登録に失敗しました\n");
        return 1;
    }
    if (install_signals() != 0) {
        perror("sigaction");
        return 1;
    }

    if (disk_free_bytes("/tmp", &disk_free) != 0) {
        perror("statvfs");
        return 1;
    }
    need_free = FILE_SIZE_BYTES * 2ULL;
    if (need_free < FILE_SIZE_BYTES + DISK_FREE_MARGIN_BYTES) {
        need_free = FILE_SIZE_BYTES + DISK_FREE_MARGIN_BYTES;
    }
    if (disk_free < need_free) {
        fprintf(stderr, "空き容量不足のため開始しません (free=%.1f MiB, need=%.1f MiB)\n",
                (double)disk_free / (1024.0 * 1024.0),
                (double)need_free / (1024.0 * 1024.0));
        return 1;
    }

    if (create_temp_file(FILE_SIZE_BYTES) != 0) {
        cleanup_tmp();
        return 1;
    }
    if (blkqueue_open(&queue, "/tmp") != 0) {
        memset(&queue, 0, sizeof(queue));
    }

    stats = calloc((size_t)THREADS, sizeof(*stats));
    workers = calloc((size_t)THREADS, sizeof(*workers));
    tids = calloc((size_t)THREADS, sizeof(*tids));
    if (stats == NULL || workers == NULL || tids == NULL) {
        fprintf(stderr, "メモリ確保に失敗しました\n");
        rc = 1;
        goto out;
    }
    for (i = 0; i < THREADS; i++) {
        stats_init(&stats[i]);
    }

    memset(&sh, 0, sizeof(sh));
    sh.fd = g_tmp_fd;
    sh.nthreads = THREADS;
    sh.block_size = BLOCK_SIZE;
    sh.file_size = FILE_SIZE_BYTES;
    sh.stats = stats;
    sh.phase = PHASE_WRITE;
    pthread_mutex_init(&sh.mu, NULL);
    pthread_cond_init(&sh.cv, NULL);

    assign_ranges(workers, THREADS, FILE_SIZE_BYTES, BLOCK_SIZE);
    for (i = 0; i < THREADS; i++) {
        workers[i].shared = &sh;
        if (pthread_create(&tids[i], NULL, io_worker, &workers[i]) != 0) {
            fprintf(stderr, "スレッド作成に失敗しました (%d)\n", i);
            shared_request_stop(&sh, STOP_IO);
            rc = 1;
            break;
        }
        started++;
    }

    if (meminfo_read(&mi_start) != 0) {
        fprintf(stderr, "/proc/meminfo の読み取りに失敗しました\n");
        shared_request_stop(&sh, STOP_IO);
        rc = 1;
    }
    mi_now = mi_start;
    memset(&prev, 0, sizeof(prev));
    memset(&cur, 0, sizeof(cur));
    prev.lat_min_ns = 0;

    display_begin(tty, g_tmp_path, &queue);
    display_started = 1;

    t_start_ms = monotonic_ms();
    t_last_ms = t_start_ms;

    while (started > 0) {
        struct timespec slp;
        uint64_t now_ms;
        double interval;
        int phase;
        int reason = STOP_NONE;
        int stats_updated = 0;

        slp.tv_sec = 0;
        slp.tv_nsec = 2000000L;
        if (queue.available) {
            blkqueue_begin_window(&queue);
        }
        for (i = 0; i < 100; i++) {
            nanosleep(&slp, NULL);
            if (g_signal_stop) {
                break;
            }
            if (queue.available) {
                blkqueue_sample(&queue);
            }
        }

        if (g_signal_stop) {
            reason = STOP_SIGNAL;
        }

        now_ms = monotonic_ms();
        elapsed_sec = (int)((now_ms - t_start_ms) / 1000ULL);
        if (DURATION > 0 && elapsed_sec >= DURATION) {
            reason = STOP_DURATION;
        }

        if (disk_free_bytes("/tmp", &disk_free) != 0) {
            reason = STOP_IO;
        } else if (disk_free < DISK_FREE_MARGIN_BYTES) {
            reason = STOP_DISK;
        }

        pthread_mutex_lock(&sh.mu);
        phase = sh.phase;
        if (sh.stop && reason == STOP_NONE) {
            reason = sh.stop_reason;
        }
        pthread_mutex_unlock(&sh.mu);

        if (now_ms - t_last_ms >= 1000ULL || reason != STOP_NONE) {
            uint64_t prev_dirty = mi_now.nr_dirty;
            uint64_t prev_wb = mi_now.nr_writeback;

            stats_snapshot(stats, THREADS, &cur);
            if (meminfo_read(&mi_now) != 0) {
                memset(&mi_now, 0, sizeof(mi_now));
            }
            mi_now.prev_nr_dirty = prev_dirty;
            mi_now.prev_nr_writeback = prev_wb;
            interval = (double)(now_ms - t_last_ms) / 1000.0;
            stats_updated = 1;
            t_last_ms = now_ms;
        } else {
            interval = (double)(now_ms - t_last_ms) / 1000.0;
        }

        display_frame(elapsed_sec, DURATION, phase, &prev, &cur, interval, &mi_now, disk_free,
                      &queue, stats_updated);
        if (stats_updated) {
            mi_now.prev_nr_dirty = mi_now.nr_dirty;
            mi_now.prev_nr_writeback = mi_now.nr_writeback;
            prev = cur;
        }

        if (queue.available) {
            blkqueue_end_window(&queue);
        }

        if (reason != STOP_NONE) {
            shared_request_stop(&sh, reason);
            break;
        }
    }

    if (display_started) {
        display_end();
        display_started = 0;
    }

    for (i = 0; i < started; i++) {
        pthread_join(tids[i], NULL);
    }

    stats_snapshot(stats, THREADS, &cur);
    if (meminfo_read(&mi_end) != 0) {
        mi_end = mi_now;
    }
    elapsed_sec = (int)((monotonic_ms() - t_start_ms) / 1000ULL);
    display_summary(elapsed_sec, sh.stop_reason ? sh.stop_reason : STOP_SIGNAL, &cur, &mi_start, &mi_end,
                    &queue);

    pthread_mutex_destroy(&sh.mu);
    pthread_cond_destroy(&sh.cv);

out:
    if (display_started) {
        display_end();
        display_started = 0;
    }
    cleanup_tmp();
    free(stats);
    free(workers);
    free(tids);
    printf("一時ファイルを削除しました\n");
    return rc;
}
