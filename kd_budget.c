/*
 * kd_budget.c - Accurate 64-bit host/cgroup RAM detection, --memory-budget,
 * and --doctor diagnostics for kd-yahs (SalukiHiC).
 *
 * MIT License
 * Copyright (c) 2026 Kairyu-DNA contributors
 */

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

#include "kd_budget.h"
#include "kd_gzio.h"

#ifdef __linux__
static int kd_read_u64_file(const char *path, uint64_t *out)
{
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    char buf[128];
    if (!fgets(buf, sizeof(buf), fp)) {
        fclose(fp);
        return 0;
    }
    fclose(fp);
    if (strncmp(buf, "max", 3) == 0) return 0;
    char *end = NULL;
    errno = 0;
    unsigned long long val = strtoull(buf, &end, 10);
    if (errno != 0 || end == buf) return 0;
    if (val >= (1ULL << 60)) return 0;
    *out = (uint64_t)val;
    return 1;
}
#endif

void kd_yahs_detect_host_memory(kd_yahs_host_mem_t *out)
{
    memset(out, 0, sizeof(*out));
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    out->logical_cpus = (ncpu > 0) ? (int)ncpu : 1;

#if defined(__APPLE__) && defined(__MACH__)
    uint64_t memsize = 0;
    size_t sz = sizeof(memsize);
    if (sysctlbyname("hw.memsize", &memsize, &sz, NULL, 0) == 0) {
        out->total_bytes = memsize;
    }
    vm_size_t page_size = 0;
    vm_statistics64_data_t vm_stats;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_page_size(mach_host_self(), &page_size) == KERN_SUCCESS &&
        host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vm_stats, &count) == KERN_SUCCESS) {
        uint64_t avail_pages = (uint64_t)vm_stats.free_count
                             + (uint64_t)vm_stats.inactive_count
                             + (uint64_t)vm_stats.purgeable_count;
        out->available_bytes = avail_pages * (uint64_t)page_size;
    }
    if (out->available_bytes == 0 || out->available_bytes > out->total_bytes) {
        out->available_bytes = out->total_bytes;
    }
#elif defined(__linux__)
    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            unsigned long long kb = 0;
            if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) {
                out->total_bytes = (uint64_t)kb * 1024ULL;
            } else if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) {
                out->available_bytes = (uint64_t)kb * 1024ULL;
            }
        }
        fclose(fp);
    }
    uint64_t cg = 0;
    if (kd_read_u64_file("/sys/fs/cgroup/memory.max", &cg) ||
        kd_read_u64_file("/sys/fs/cgroup/memory/memory.limit_in_bytes", &cg)) {
        if (cg > 0 && (out->total_bytes == 0 || cg < out->total_bytes)) {
            out->cgroup_limit_bytes = cg;
            out->has_cgroup_limit = 1;
        }
    }
    if (out->available_bytes == 0) {
        out->available_bytes = out->total_bytes;
    }
#else
    long pages = sysconf(_SC_PHYS_PAGES);
    long psize = sysconf(_SC_PAGESIZE);
    if (pages > 0 && psize > 0) {
        out->total_bytes = (uint64_t)pages * (uint64_t)psize;
        out->available_bytes = out->total_bytes;
    }
#endif
}

int kd_yahs_parse_memory_budget(const char *arg, uint64_t *out_bytes, int *is_auto)
{
    if (!arg || arg[0] == '\0') return 0;
    if (is_auto) *is_auto = 0;
    if (strcmp(arg, "auto") == 0 || strcmp(arg, "AUTO") == 0) {
        if (out_bytes) *out_bytes = 0;
        if (is_auto) *is_auto = 1;
        return 1;
    }

    char *end = NULL;
    errno = 0;
    double val = strtod(arg, &end);
    if (errno != 0 || end == arg || !(val > 0.0) || !isfinite(val)) return 0;
    while (*end && isspace((unsigned char)*end)) ++end;

    double mult = 1.0;
    if (*end == '\0' || strcmp(end, "B") == 0 || strcmp(end, "b") == 0) {
        mult = 1.0;
    } else if (strcmp(end, "K") == 0 || strcmp(end, "k") == 0 ||
               strcmp(end, "KB") == 0 || strcmp(end, "KiB") == 0 || strcmp(end, "kb") == 0) {
        mult = 1024.0;
    } else if (strcmp(end, "M") == 0 || strcmp(end, "m") == 0 ||
               strcmp(end, "MB") == 0 || strcmp(end, "MiB") == 0 || strcmp(end, "mb") == 0) {
        mult = 1024.0 * 1024.0;
    } else if (strcmp(end, "G") == 0 || strcmp(end, "g") == 0 ||
               strcmp(end, "GB") == 0 || strcmp(end, "GiB") == 0 || strcmp(end, "gb") == 0) {
        mult = 1024.0 * 1024.0 * 1024.0;
    } else if (strcmp(end, "T") == 0 || strcmp(end, "t") == 0 ||
               strcmp(end, "TB") == 0 || strcmp(end, "TiB") == 0 || strcmp(end, "tb") == 0) {
        mult = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    } else {
        return 0;
    }

    double bytes = val * mult;
    if (bytes < (64.0 * 1024.0 * 1024.0)) return 0;
    if (out_bytes) *out_bytes = (uint64_t)bytes;
    return 1;
}

void kd_yahs_print_doctor(FILE *fp, const char *kd_version, const char *upstream_version)
{
    kd_yahs_host_mem_t host;
    kd_yahs_detect_host_memory(&host);
    const double GiB = 1024.0 * 1024.0 * 1024.0;
    uint64_t host_cap = host.total_bytes;
    if (host.has_cgroup_limit && (host_cap == 0 || host.cgroup_limit_bytes < host_cap)) {
        host_cap = host.cgroup_limit_bytes;
    }
    uint64_t auto_budget = (host_cap > 0) ? (host_cap * 4ULL / 5ULL) : (8ULL << 30);

#if defined(__aarch64__) || defined(_M_ARM64)
    const char *arch = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    const char *arch = "x86_64";
#else
    const char *arch = "other";
#endif

    fprintf(fp, "kd-yahs doctor\n");
    fprintf(fp, "  version:           %s (upstream yahs %s)\n", kd_version, upstream_version);
    fprintf(fp, "  arch:              %s\n", arch);
    fprintf(fp, "  io_backend:        %s\n", kd_gzio_backend_name());
    fprintf(fp, "  logical_cpus:      %d\n", host.logical_cpus);
    fprintf(fp, "  host_ram_gib:      %.2f\n", host.total_bytes / GiB);
    fprintf(fp, "  available_ram_gib: %.2f\n", host.available_bytes / GiB);
    if (host.has_cgroup_limit) {
        fprintf(fp, "  cgroup_limit_gib:  %.2f\n", host.cgroup_limit_bytes / GiB);
    } else {
        fprintf(fp, "  cgroup_limit_gib:  none\n");
    }
    fprintf(fp, "  auto_budget_gib:   %.2f\n", auto_budget / GiB);
}
