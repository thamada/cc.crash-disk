#ifndef BENCH_H
#define BENCH_H

#define _GNU_SOURCE

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#ifndef DURATION
#define DURATION 0
#endif

#ifndef FILE_SIZE_MB
#define FILE_SIZE_MB 512
#endif

#ifndef THREADS
#define THREADS 128
#endif

#ifndef BLOCK_SIZE
#define BLOCK_SIZE 4096
#endif

#define FILE_SIZE_BYTES ((FILE_SIZE_MB) * 1024ULL * 1024ULL)

#define FILE_SIZE_MB_MIN 1
#define FILE_SIZE_MB_MAX 4096
#define THREADS_MIN 1
#define THREADS_MAX 256
#define BLOCK_SIZE_MIN 512
#define BLOCK_SIZE_MAX 65536
#define DURATION_MAX 86400

#define DISK_FREE_MARGIN_BYTES (512ULL * 1024ULL * 1024ULL)
#define HIST_BINS 512
#define HIST_BIN_NS 100000ULL

enum phase {
    PHASE_WRITE = 0,
    PHASE_READ_HIT = 1,
    PHASE_READ_MISS = 2,
    PHASE_COUNT = 3
};

enum stop_reason {
    STOP_NONE = 0,
    STOP_SIGNAL = 1,
    STOP_DURATION = 2,
    STOP_DISK = 3,
    STOP_IO = 4
};

enum knob_id {
    KNOB_THR = 0,
    KNOB_GAP = 1,
    KNOB_LOCK = 2,
    KNOB_COUNT = 3
};

#define PHASE_LOCK_OFF (-1)
#define GAP_LEVEL_COUNT 11

struct hist {
    uint64_t bins[HIST_BINS];
    uint64_t overflow;
};

struct worker_stats {
    _Atomic uint64_t ops;
    _Atomic uint64_t bytes;
    _Atomic uint64_t read_ops;
    _Atomic uint64_t write_ops;
    _Atomic uint64_t lat_sum_ns;
    _Atomic uint64_t lat_min_ns;
    _Atomic uint64_t lat_max_ns;
    _Atomic uint64_t hist_bins[HIST_BINS];
    _Atomic uint64_t hist_overflow;
};

struct snapshot {
    uint64_t ops;
    uint64_t bytes;
    uint64_t read_ops;
    uint64_t write_ops;
    uint64_t lat_sum_ns;
    uint64_t lat_min_ns;
    uint64_t lat_max_ns;
    struct hist hist;
};

struct meminfo {
    uint64_t cached_kb;
    uint64_t dirty_kb;
    uint64_t writeback_kb;
    uint64_t mem_available_kb;
    uint64_t nr_dirty;
    uint64_t nr_writeback;
    uint64_t nr_dirty_threshold;
    uint64_t prev_nr_dirty;
    uint64_t prev_nr_writeback;
};

#define QUEUE_BAR_WIDTH 20
#define BLKDEV_NAME_MAX 64

struct blkqueue {
    int available;
    char disk_name[BLKDEV_NAME_MAX];
    unsigned inflight;
    unsigned nr_requests;
    unsigned prev_inflight;
    unsigned window_peak;
    unsigned min_inflight;
    unsigned max_inflight;
    int samples;
};

struct live_knobs {
    int selected;
    int active_threads;
    unsigned gap_us;
    int phase_lock;
};

struct worker;

struct shared {
    int fd;
    int nthreads;
    int max_threads;
    int active_threads;
    _Atomic unsigned gap_us;
    int phase_lock;
    size_t block_size;
    uint64_t file_size;
    struct worker_stats *stats;
    struct worker *workers;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int generation;
    int done_count;
    int phase;
    int stop;
    int stop_reason;
};

struct worker {
    int id;
    off_t start;
    off_t end;
    struct shared *shared;
};

extern volatile sig_atomic_t g_signal_stop;

const char *phase_name(int phase);
const char *stop_reason_name(int reason);

void stats_init(struct worker_stats *st);
void stats_record(struct worker_stats *st, uint64_t lat_ns, uint64_t nbytes, int is_write);
void stats_snapshot(const struct worker_stats *stats, int nthreads, struct snapshot *out);
uint64_t hist_percentile_ns(const struct hist *h, uint64_t total, double p);

int meminfo_read(struct meminfo *out);
int disk_free_bytes(const char *path, uint64_t *out);

int blkqueue_open(struct blkqueue *q, const char *path);
int blkqueue_sample(struct blkqueue *q);
void blkqueue_begin_window(struct blkqueue *q);
void blkqueue_end_window(struct blkqueue *q);
void blkqueue_format_bar(const struct blkqueue *q, char *buf, size_t bufsz);

void display_header(void);
void display_begin(int tty, const char *tmp_path, const struct blkqueue *q);
void display_end(void);
void display_queue_bar(const struct blkqueue *q, int tty);
void display_writeback_bars(const struct meminfo *mi, int tty);
void display_frame(int elapsed_sec, int duration_sec, int phase, const struct snapshot *prev,
                   const struct snapshot *cur, double interval_sec, const struct meminfo *mi,
                   uint64_t disk_free, const struct blkqueue *q, int stats_updated,
                   const struct live_knobs *knobs);
void display_tick(int elapsed_sec, int duration_sec, int phase, const struct snapshot *prev,
                  const struct snapshot *cur, double interval_sec, const struct meminfo *mi,
                  uint64_t disk_free, const struct blkqueue *q, const struct live_knobs *knobs);
void display_summary(int elapsed_sec, int reason, const struct snapshot *total,
                     const struct meminfo *mi_start, const struct meminfo *mi_end,
                     const struct blkqueue *q);

void *io_worker(void *arg);
void shared_request_stop(struct shared *sh, int reason);
void shared_assign_ranges(struct shared *sh);
void shared_snapshot_knobs(struct shared *sh, struct live_knobs *out, int selected);
void shared_adjust_knob(struct shared *sh, int selected, int dir);
const char *phase_lock_name(int phase_lock);
unsigned gap_level_us(int index);
int gap_level_index(unsigned gap_us);

#endif
