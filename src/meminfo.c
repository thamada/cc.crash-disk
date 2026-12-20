#include "bench.h"

#include <string.h>
#include <sys/statvfs.h>

static int parse_kb_line(const char *line, const char *key, uint64_t *out)
{
    size_t n = strlen(key);
    const char *p;
    unsigned long long v;

    if (strncmp(line, key, n) != 0) {
        return 0;
    }
    p = line + n;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (sscanf(p, "%llu", &v) != 1) {
        return 0;
    }
    *out = (uint64_t)v;
    return 1;
}

int meminfo_read(struct meminfo *out)
{
    FILE *fp;
    char line[256];
    int got = 0;

    memset(out, 0, sizeof(*out));
    fp = fopen("/proc/meminfo", "r");
    if (fp == NULL) {
        return -1;
    }
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (parse_kb_line(line, "Cached:", &out->cached_kb)) {
            got++;
        } else if (parse_kb_line(line, "Dirty:", &out->dirty_kb)) {
            got++;
        } else if (parse_kb_line(line, "Writeback:", &out->writeback_kb)) {
            got++;
        } else if (parse_kb_line(line, "MemAvailable:", &out->mem_available_kb)) {
            got++;
        }
    }
    fclose(fp);
    return got >= 3 ? 0 : -1;
}

int disk_free_bytes(const char *path, uint64_t *out)
{
    struct statvfs st;

    if (statvfs(path, &st) != 0) {
        return -1;
    }
    *out = (uint64_t)st.f_bavail * (uint64_t)st.f_frsize;
    return 0;
}
