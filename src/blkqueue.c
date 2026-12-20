#include "bench.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static void unescape_mount(char *s)
{
    char *r = s;
    char *w = s;

    while (*r != '\0') {
        if (r[0] == '\\' && r[1] >= '0' && r[1] <= '7' &&
            r[2] >= '0' && r[2] <= '7' && r[3] >= '0' && r[3] <= '7') {
            *w++ = (char)((r[1] - '0') * 64 + (r[2] - '0') * 8 + (r[3] - '0'));
            r += 4;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

static int path_is_under(const char *path, const char *mountpoint)
{
    size_t n = strlen(mountpoint);

    if (strcmp(mountpoint, "/") == 0) {
        return path[0] == '/';
    }
    if (strncmp(path, mountpoint, n) != 0) {
        return 0;
    }
    return path[n] == '\0' || path[n] == '/';
}

static int parse_mountinfo_line(char *line, unsigned *maj, unsigned *min,
                                char *mountpoint, size_t mnt_sz,
                                char *fstype, size_t fs_sz,
                                char *source, size_t src_sz,
                                char *super, size_t super_sz)
{
    char *sep;
    char *p;
    unsigned ma = 0;
    unsigned mi = 0;

    sep = strstr(line, " - ");
    if (sep == NULL) {
        return -1;
    }
    *sep = '\0';
    p = line;
    /* skip mount id and parent id */
    p = strchr(p, ' ');
    if (p == NULL) {
        return -1;
    }
    p = strchr(p + 1, ' ');
    if (p == NULL) {
        return -1;
    }
    if (sscanf(p + 1, "%u:%u", &ma, &mi) != 2) {
        return -1;
    }
    p = strchr(p + 1, ' ');
    if (p == NULL) {
        return -1;
    }
    p = strchr(p + 1, ' ');
    if (p == NULL) {
        return -1;
    }
    p++;
    {
        char *end = strchr(p, ' ');
        size_t n;

        if (end == NULL) {
            return -1;
        }
        n = (size_t)(end - p);
        if (n >= mnt_sz) {
            n = mnt_sz - 1;
        }
        memcpy(mountpoint, p, n);
        mountpoint[n] = '\0';
        unescape_mount(mountpoint);
    }

    p = sep + 3;
    {
        char *end = strchr(p, ' ');
        size_t n;

        if (end == NULL) {
            return -1;
        }
        n = (size_t)(end - p);
        if (n >= fs_sz) {
            n = fs_sz - 1;
        }
        memcpy(fstype, p, n);
        fstype[n] = '\0';
        p = end + 1;
    }
    {
        char *end = strchr(p, ' ');
        size_t n;

        if (end == NULL) {
            n = strlen(p);
            if (n > 0 && p[n - 1] == '\n') {
                n--;
            }
            if (n >= src_sz) {
                n = src_sz - 1;
            }
            memcpy(source, p, n);
            source[n] = '\0';
            super[0] = '\0';
        } else {
            size_t n = (size_t)(end - p);
            if (n >= src_sz) {
                n = src_sz - 1;
            }
            memcpy(source, p, n);
            source[n] = '\0';
            snprintf(super, super_sz, "%s", end + 1);
            {
                size_t sl = strlen(super);
                if (sl > 0 && super[sl - 1] == '\n') {
                    super[sl - 1] = '\0';
                }
            }
        }
    }

    *maj = ma;
    *min = mi;
    return 0;
}

static int find_mount_for_path(const char *path, unsigned *maj, unsigned *min,
                               char *fstype, size_t fs_sz, char *source, size_t src_sz,
                               char *super, size_t super_sz)
{
    FILE *fp;
    char line[4096];
    size_t best = 0;
    int found = 0;

    fp = fopen("/proc/self/mountinfo", "r");
    if (fp == NULL) {
        return -1;
    }
    while (fgets(line, sizeof(line), fp) != NULL) {
        unsigned ma = 0;
        unsigned mi = 0;
        char mountpoint[PATH_MAX];
        char fs[64];
        char src[PATH_MAX];
        char opts[2048];
        size_t n;

        if (parse_mountinfo_line(line, &ma, &mi, mountpoint, sizeof(mountpoint),
                                 fs, sizeof(fs), src, sizeof(src), opts, sizeof(opts)) != 0) {
            continue;
        }
        if (!path_is_under(path, mountpoint)) {
            continue;
        }
        n = strlen(mountpoint);
        if (!found || n >= best) {
            best = n;
            *maj = ma;
            *min = mi;
            snprintf(fstype, fs_sz, "%s", fs);
            snprintf(source, src_sz, "%s", src);
            snprintf(super, super_sz, "%s", opts);
            found = 1;
        }
    }
    fclose(fp);
    return found ? 0 : -1;
}

static int extract_upperdir(const char *super, char *out, size_t out_sz)
{
    const char *p = strstr(super, "upperdir=");
    const char *end;
    size_t n;

    if (p == NULL) {
        return -1;
    }
    p += 9;
    end = strchr(p, ',');
    n = end != NULL ? (size_t)(end - p) : strlen(p);
    if (n == 0 || n >= out_sz) {
        return -1;
    }
    memcpy(out, p, n);
    out[n] = '\0';
    return 0;
}

static int dev_from_path(const char *path, unsigned *maj, unsigned *min)
{
    struct stat st;

    if (stat(path, &st) != 0) {
        return -1;
    }
    if (!S_ISBLK(st.st_mode) && major(st.st_dev) == 0) {
        return -1;
    }
    if (S_ISBLK(st.st_mode)) {
        *maj = major(st.st_rdev);
        *min = minor(st.st_rdev);
    } else {
        *maj = major(st.st_dev);
        *min = minor(st.st_dev);
    }
    return (*maj == 0) ? -1 : 0;
}

static int fallback_block_from_mountinfo(unsigned *maj, unsigned *min)
{
    FILE *fp;
    char line[4096];

    fp = fopen("/proc/self/mountinfo", "r");
    if (fp == NULL) {
        return -1;
    }
    while (fgets(line, sizeof(line), fp) != NULL) {
        unsigned ma = 0;
        unsigned mi = 0;
        char mountpoint[PATH_MAX];
        char fs[64];
        char src[PATH_MAX];
        char opts[2048];
        char sysfs[64];

        if (parse_mountinfo_line(line, &ma, &mi, mountpoint, sizeof(mountpoint),
                                 fs, sizeof(fs), src, sizeof(src), opts, sizeof(opts)) != 0) {
            continue;
        }
        if (ma == 0 || strncmp(src, "/dev/", 5) != 0) {
            continue;
        }
        if (snprintf(sysfs, sizeof(sysfs), "/sys/dev/block/%u:%u", ma, mi) >= (int)sizeof(sysfs)) {
            continue;
        }
        if (access(sysfs, F_OK) == 0) {
            *maj = ma;
            *min = mi;
            fclose(fp);
            return 0;
        }
    }
    fclose(fp);
    return -1;
}

static int resolve_block_dev(const char *path, unsigned *maj, unsigned *min)
{
    unsigned ma = 0;
    unsigned mi = 0;
    char fstype[64];
    char source[PATH_MAX];
    char super[2048];
    char upper[PATH_MAX];

    if (find_mount_for_path(path, &ma, &mi, fstype, sizeof(fstype),
                            source, sizeof(source), super, sizeof(super)) != 0) {
        return dev_from_path(path, maj, min);
    }

    if (ma != 0) {
        char sysfs[64];
        if (snprintf(sysfs, sizeof(sysfs), "/sys/dev/block/%u:%u", ma, mi) >= (int)sizeof(sysfs)) {
            return dev_from_path(path, maj, min);
        }
        if (access(sysfs, F_OK) == 0) {
            *maj = ma;
            *min = mi;
            return 0;
        }
    }

    if (strcmp(fstype, "overlay") == 0 &&
        extract_upperdir(super, upper, sizeof(upper)) == 0 &&
        dev_from_path(upper, maj, min) == 0) {
        return 0;
    }

    if (strncmp(source, "/dev/", 5) == 0 && dev_from_path(source, maj, min) == 0) {
        return 0;
    }

    if (dev_from_path(path, maj, min) == 0) {
        return 0;
    }
    return fallback_block_from_mountinfo(maj, min);
}

static int read_sysfs_line(const char *path, char *buf, size_t bufsz)
{
    FILE *fp;

    fp = fopen(path, "r");
    if (fp == NULL) {
        return -1;
    }
    if (fgets(buf, (int)bufsz, fp) == NULL) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    {
        size_t n = strlen(buf);
        if (n > 0 && buf[n - 1] == '\n') {
            buf[n - 1] = '\0';
        }
    }
    return 0;
}

static int disk_name_from_dev(unsigned maj, unsigned min, char *disk, size_t disk_sz)
{
    char sysfs[64];
    char resolved[PATH_MAX];
    char part_path[PATH_MAX];
    char *slash;
    const char *base;

    if (snprintf(sysfs, sizeof(sysfs), "/sys/dev/block/%u:%u", maj, min) >= (int)sizeof(sysfs)) {
        return -1;
    }
    if (realpath(sysfs, resolved) == NULL) {
        return -1;
    }
    if (strlen(resolved) + 11 >= sizeof(part_path)) {
        return -1;
    }
    memcpy(part_path, resolved, strlen(resolved) + 1);
    memcpy(part_path + strlen(resolved), "/partition", 11);
    if (access(part_path, F_OK) == 0) {
        slash = strrchr(resolved, '/');
        if (slash == NULL) {
            return -1;
        }
        *slash = '\0';
    }
    base = strrchr(resolved, '/');
    base = (base != NULL) ? base + 1 : resolved;
    if (base[0] == '\0' || strlen(base) >= disk_sz) {
        return -1;
    }
    snprintf(disk, disk_sz, "%s", base);
    return 0;
}

static int read_inflight(const char *disk, unsigned *inflight)
{
    char path[PATH_MAX];
    char line[512];
    unsigned long vals[11];
    int n = 0;
    char *p;

    if (snprintf(path, sizeof(path), "/sys/block/%s/stat", disk) >= (int)sizeof(path)) {
        return -1;
    }
    if (read_sysfs_line(path, line, sizeof(line)) != 0) {
        return -1;
    }
    p = line;
    while (n < 11) {
        char *end = NULL;
        unsigned long v;

        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        v = strtoul(p, &end, 10);
        if (end == p) {
            break;
        }
        vals[n++] = v;
        p = end;
    }
    if (n < 9) {
        return -1;
    }
    *inflight = (unsigned)vals[8];
    return 0;
}

static int read_nr_requests(const char *disk, unsigned *nr)
{
    char path[PATH_MAX];
    char line[64];
    unsigned long v;

    if (snprintf(path, sizeof(path), "/sys/block/%s/queue/nr_requests", disk) >= (int)sizeof(path)) {
        return -1;
    }
    if (read_sysfs_line(path, line, sizeof(line)) != 0) {
        return -1;
    }
    v = strtoul(line, NULL, 10);
    if (v == 0) {
        return -1;
    }
    *nr = (unsigned)v;
    return 0;
}

int blkqueue_open(struct blkqueue *q, const char *path)
{
    unsigned maj = 0;
    unsigned min = 0;

    memset(q, 0, sizeof(*q));
    q->min_inflight = UINT_MAX;
    if (resolve_block_dev(path, &maj, &min) != 0) {
        return -1;
    }
    if (disk_name_from_dev(maj, min, q->disk_name, sizeof(q->disk_name)) != 0) {
        return -1;
    }
    if (read_nr_requests(q->disk_name, &q->nr_requests) != 0) {
        return -1;
    }
    q->available = 1;
    return blkqueue_sample(q);
}

void blkqueue_begin_window(struct blkqueue *q)
{
    q->window_peak = 0;
}

void blkqueue_end_window(struct blkqueue *q)
{
    q->prev_inflight = q->window_peak;
    q->window_peak = 0;
}

int blkqueue_sample(struct blkqueue *q)
{
    unsigned inflight = 0;

    if (!q->available) {
        return -1;
    }
    if (read_inflight(q->disk_name, &inflight) != 0) {
        q->available = 0;
        return -1;
    }
    q->inflight = inflight;
    if (inflight > q->window_peak) {
        q->window_peak = inflight;
    }
    if (inflight < q->min_inflight) {
        q->min_inflight = inflight;
    }
    if (inflight > q->max_inflight) {
        q->max_inflight = inflight;
    }
    q->samples++;
    return 0;
}

void blkqueue_format_bar(const struct blkqueue *q, char *buf, size_t bufsz)
{
    char bar[QUEUE_BAR_WIDTH + 1];
    unsigned filled;
    unsigned i;
    const char *trend = "=";
    unsigned cap;

    if (!q->available || q->nr_requests == 0) {
        snprintf(buf, bufsz, "Queue: n/a");
        return;
    }

    cap = q->nr_requests;
    filled = (q->window_peak * QUEUE_BAR_WIDTH) / cap;
    if (q->window_peak > 0 && filled == 0) {
        filled = 1;
    }
    if (filled > QUEUE_BAR_WIDTH) {
        filled = QUEUE_BAR_WIDTH;
    }
    for (i = 0; i < QUEUE_BAR_WIDTH; i++) {
        bar[i] = (i < filled) ? '#' : '-';
    }
    bar[QUEUE_BAR_WIDTH] = '\0';

    if (q->samples > 1 && q->window_peak > q->prev_inflight) {
        trend = "+";
    } else if (q->samples > 1 && q->window_peak < q->prev_inflight) {
        trend = "-";
    }

    snprintf(buf, bufsz, "Queue %-8s [%s] cur %3u  peak %3u / %u %s",
             q->disk_name, bar, q->inflight, q->window_peak, q->nr_requests, trend);
}
