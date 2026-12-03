/*
 * kd_gzio.h - Fast BGZF, gzip, and plain-file reader for kd-yahs (SalukiHiC)
 * with libdeflate acceleration and automatic zlib streaming fallback.
 *
 * MIT License
 * Copyright (c) 2026 Kairyu-DNA contributors
 */

#ifndef KD_YAHS_GZIO_H
#define KD_YAHS_GZIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kd_gz_s kd_gz_t;

const char *kd_gzio_backend_name(void);
kd_gz_t *kd_gzopen(const char *path, const char *mode);
kd_gz_t *kd_gzdopen(int fd, const char *mode);
int kd_gzread(kd_gz_t *fp, void *buf, unsigned int len);
long kd_gzseek(kd_gz_t *fp, long offset, int whence);
int kd_gzclose(kd_gz_t *fp);

#ifdef __cplusplus
}
#endif

#endif /* KD_YAHS_GZIO_H */
