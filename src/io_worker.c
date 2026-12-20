#include "bench.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

volatile sig_atomic_t g_signal_stop = 0;

static uint64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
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
        int next = (sh->phase + 1) % PHASE_COUNT;
        if (next == PHASE_READ_MISS) {
            posix_fadvise(sh->fd, 0, 0, POSIX_FADV_DONTNEED);
        }
        sh->phase = next;
        sh->done_count = 0;
        sh->generation++;
        pthread_cond_broadcast(&sh->cv);
    }
    pthread_mutex_unlock(&sh->mu);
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
