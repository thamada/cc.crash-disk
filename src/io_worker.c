#include "bench.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

volatile sig_atomic_t g_signal_stop = 0;

static const unsigned g_gap_levels_us[GAP_LEVEL_COUNT] = {
    0, 50, 100, 250, 500, 1000, 2000, 5000, 10000, 20000, 50000
};

static uint64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int thread_step(int n)
{
    if (n < 8) {
        return 1;
    }
    if (n < 32) {
        return 2;
    }
    if (n < 128) {
        return 8;
    }
    return 16;
}

unsigned gap_level_us(int index)
{
    if (index < 0) {
        index = 0;
    }
    if (index >= GAP_LEVEL_COUNT) {
        index = GAP_LEVEL_COUNT - 1;
    }
    return g_gap_levels_us[index];
}

int gap_level_index(unsigned gap_us)
{
    int i;
    int best = 0;

    for (i = 0; i < GAP_LEVEL_COUNT; i++) {
        if (g_gap_levels_us[i] == gap_us) {
            return i;
        }
        if (g_gap_levels_us[i] < gap_us) {
            best = i;
        }
    }
    return best;
}

const char *phase_lock_name(int phase_lock)
{
    if (phase_lock == PHASE_LOCK_OFF) {
        return "OFF";
    }
    return phase_name(phase_lock);
}

void shared_assign_ranges(struct shared *sh)
{
    uint64_t total_blocks;
    uint64_t base;
    uint64_t rem;
    uint64_t cursor = 0;
    int nthreads;
    int i;

    if (sh == NULL || sh->workers == NULL || sh->block_size == 0) {
        return;
    }

    nthreads = sh->active_threads;
    if (nthreads < 1) {
        nthreads = 1;
    }
    if (nthreads > sh->max_threads) {
        nthreads = sh->max_threads;
    }

    total_blocks = sh->file_size / (uint64_t)sh->block_size;
    base = total_blocks / (uint64_t)nthreads;
    rem = total_blocks % (uint64_t)nthreads;

    for (i = 0; i < sh->max_threads; i++) {
        sh->workers[i].id = i;
        if (i < nthreads) {
            uint64_t n = base + (i < (int)rem ? 1 : 0);
            sh->workers[i].start = (off_t)(cursor * (uint64_t)sh->block_size);
            cursor += n;
            sh->workers[i].end = (off_t)(cursor * (uint64_t)sh->block_size);
        } else {
            sh->workers[i].start = 0;
            sh->workers[i].end = 0;
        }
    }
}

void shared_snapshot_knobs(struct shared *sh, struct live_knobs *out, int selected)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->selected = selected;
    out->phase_lock = PHASE_LOCK_OFF;
    if (sh == NULL) {
        return;
    }
    pthread_mutex_lock(&sh->mu);
    out->active_threads = sh->active_threads;
    out->phase_lock = sh->phase_lock;
    pthread_mutex_unlock(&sh->mu);
    out->gap_us = atomic_load(&sh->gap_us);
}

void shared_adjust_knob(struct shared *sh, int selected, int dir)
{
    int step;
    int idx;
    int lock;

    if (sh == NULL || dir == 0) {
        return;
    }

    if (selected == KNOB_THR) {
        pthread_mutex_lock(&sh->mu);
        step = thread_step(sh->active_threads);
        sh->active_threads += (dir > 0) ? step : -step;
        if (sh->active_threads < 1) {
            sh->active_threads = 1;
        }
        if (sh->active_threads > sh->max_threads) {
            sh->active_threads = sh->max_threads;
        }
        pthread_mutex_unlock(&sh->mu);
        return;
    }

    if (selected == KNOB_GAP) {
        /* 右で間隔を短くし、左で間隔を長くする */
        idx = gap_level_index(atomic_load(&sh->gap_us));
        idx += (dir > 0) ? -1 : 1;
        atomic_store(&sh->gap_us, gap_level_us(idx));
        return;
    }

    if (selected == KNOB_LOCK) {
        pthread_mutex_lock(&sh->mu);
        lock = sh->phase_lock;
        if (dir > 0) {
            if (lock == PHASE_LOCK_OFF) {
                lock = PHASE_WRITE;
            } else if (lock == PHASE_READ_MISS) {
                lock = PHASE_LOCK_OFF;
            } else {
                lock++;
            }
        } else {
            if (lock == PHASE_LOCK_OFF) {
                lock = PHASE_READ_MISS;
            } else if (lock == PHASE_WRITE) {
                lock = PHASE_LOCK_OFF;
            } else {
                lock--;
            }
        }
        sh->phase_lock = lock;
        pthread_mutex_unlock(&sh->mu);
    }
}

void shared_request_stop(struct shared *sh, int reason)
{
    pthread_mutex_lock(&sh->mu);
    if (!sh->stop) {
        sh->stop = 1;
        sh->stop_reason = reason;
    }
    pthread_cond_broadcast(&sh->cv);
    pthread_mutex_unlock(&sh->mu);
}

static int wait_turn(struct shared *sh, int *local_gen)
{
    pthread_mutex_lock(&sh->mu);
    while (!sh->stop && !g_signal_stop && sh->generation == *local_gen) {
        pthread_cond_wait(&sh->cv, &sh->mu);
    }
    if (sh->stop || g_signal_stop) {
        pthread_mutex_unlock(&sh->mu);
        return -1;
    }
    *local_gen = sh->generation;
    pthread_mutex_unlock(&sh->mu);
    return 0;
}

static void finish_pass(struct shared *sh)
{
    pthread_mutex_lock(&sh->mu);
    sh->done_count++;
    if (sh->done_count >= sh->nthreads && !sh->stop) {
        int next;

        if (sh->phase_lock == PHASE_LOCK_OFF) {
            next = (sh->phase + 1) % PHASE_COUNT;
        } else {
            next = sh->phase_lock;
        }
        if (next == PHASE_READ_MISS) {
            posix_fadvise(sh->fd, 0, 0, POSIX_FADV_DONTNEED);
        }
        sh->phase = next;
        shared_assign_ranges(sh);
        sh->done_count = 0;
        sh->generation++;
        pthread_cond_broadcast(&sh->cv);
    }
    pthread_mutex_unlock(&sh->mu);
}

static void sleep_gap_us(unsigned gap_us)
{
    struct timespec req;
    struct timespec rem;

    if (gap_us == 0) {
        return;
    }
    req.tv_sec = (time_t)(gap_us / 1000000U);
    req.tv_nsec = (long)(gap_us % 1000000U) * 1000L;
    while (nanosleep(&req, &rem) != 0) {
        if (errno != EINTR || g_signal_stop) {
            break;
        }
        req = rem;
    }
}

static int do_io_pass(struct worker *w, int phase, unsigned char *buf)
{
    struct shared *sh = w->shared;
    off_t off;
    int is_write = (phase == PHASE_WRITE);

    for (off = w->start; off < w->end; off += (off_t)sh->block_size) {
        size_t chunk = sh->block_size;
        ssize_t n;
        uint64_t t0;
        uint64_t t1;

        if (sh->stop || g_signal_stop) {
            return 0;
        }
        if ((uint64_t)(w->end - off) < (uint64_t)chunk) {
            chunk = (size_t)(w->end - off);
        }

        t0 = now_ns();
        if (is_write) {
            n = pwrite(sh->fd, buf, chunk, off);
        } else {
            n = pread(sh->fd, buf, chunk, off);
        }
        t1 = now_ns();

        if (n < 0) {
            if (errno == EINTR) {
                off -= (off_t)sh->block_size;
                continue;
            }
            shared_request_stop(sh, errno == ENOSPC ? STOP_DISK : STOP_IO);
            return -1;
        }
        if ((size_t)n != chunk) {
            shared_request_stop(sh, STOP_IO);
            return -1;
        }
        stats_record(&sh->stats[w->id], t1 - t0, (uint64_t)n, is_write);
        if (is_write) {
            sleep_gap_us(atomic_load(&sh->gap_us));
        }
    }
    return 0;
}

void *io_worker(void *arg)
{
    struct worker *w = arg;
    struct shared *sh = w->shared;
    unsigned char *buf;
    int local_gen = 0;

    buf = malloc(sh->block_size);
    if (buf == NULL) {
        shared_request_stop(sh, STOP_IO);
        return NULL;
    }
    memset(buf, 0xA5, sh->block_size);

    for (;;) {
        int phase;

        pthread_mutex_lock(&sh->mu);
        if (sh->stop || g_signal_stop) {
            pthread_mutex_unlock(&sh->mu);
            break;
        }
        phase = sh->phase;
        pthread_mutex_unlock(&sh->mu);

        if (do_io_pass(w, phase, buf) != 0) {
            break;
        }
        if (sh->stop || g_signal_stop) {
            break;
        }
        finish_pass(sh);
        if (wait_turn(sh, &local_gen) != 0) {
            break;
        }
    }

    free(buf);
    return NULL;
}
