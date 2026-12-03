/*
 * kd_budget.h - Accurate 64-bit host/cgroup RAM detection, --memory-budget,
 * and --doctor diagnostics for kd-yahs (SalukiHiC).
 *
 * MIT License
 * Copyright (c) 2026 Kairyu-DNA contributors
 */

#ifndef KD_YAHS_BUDGET_H
#define KD_YAHS_BUDGET_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t total_bytes;
    uint64_t available_bytes;
    uint64_t cgroup_limit_bytes;
    int has_cgroup_limit;
    int logical_cpus;
} kd_yahs_host_mem_t;

int kd_yahs_parse_memory_budget(const char *arg, uint64_t *out_bytes, int *is_auto);
void kd_yahs_detect_host_memory(kd_yahs_host_mem_t *out);
void kd_yahs_print_doctor(FILE *fp, const char *kd_version, const char *upstream_version);

#ifdef __cplusplus
}
#endif

#endif /* KD_YAHS_BUDGET_H */
