/*
 * kd_gzio.c - Fast BGZF, gzip, and plain-file reader for kd-yahs (SalukiHiC)
 * with libdeflate acceleration and automatic zlib streaming fallback.
 *
 * MIT License
 * Copyright (c) 2026 Kairyu-DNA contributors
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#ifdef HAVE_LIBDEFLATE
#include <libdeflate.h>
#endif

#include "kd_gzio.h"

#define KD_GZIO_BUF_SIZE       (262144u)
#define KD_GZIO_BGZF_MAX_BLOCK (65536u)
#define KD_GZIO_COMP_CAP       (4ULL << 20)
#define KD_GZIO_UNCOMP_CAP     (8ULL << 20)

static int kd_gzio_force_zlib(void)
{
    const char *v = getenv("KD_YAHS_FORCE_ZLIB");
    return (v != NULL && v[0] != '\0' && strcmp(v, "0") != 0);
}

const char *kd_gzio_backend_name(void)
{
#ifdef HAVE_LIBDEFLATE
    return kd_gzio_force_zlib() ? "zlib (forced via KD_YAHS_FORCE_ZLIB)" : "libdeflate (BGZF + gzip) + zlib-streaming-fallback";
#else
    return "zlib (compiled without libdeflate)";
#endif
}

typedef enum {
    KD_MODE_ZLIB  = 0,
    KD_MODE_PLAIN = 1,
    KD_MODE_MEM   = 2,
    KD_MODE_BGZF  = 3
} kd_gz_mode_t;

struct kd_gz_s {
    kd_gz_mode_t mode;
    int fd;
    int eof;
    gzFile gz;

    uint8_t *mem_buf;
    size_t mem_pos;
    size_t mem_len;

    uint8_t *raw_buf;
    size_t raw_cap;
    size_t raw_pos;
    size_t raw_len;

#ifdef HAVE_LIBDEFLATE
    struct libdeflate_decompressor *decomp;
    uint8_t *out_buf;
    size_t out_pos;
    size_t out_len;
#endif
};

static int kd_read_exact(int fd, uint8_t *dst, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, dst + got, n - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return (int)got;
        got += (size_t)r;
    }
    return (int)got;
}

#ifdef HAVE_LIBDEFLATE
static int kd_is_bgzf_header(const uint8_t *hdr, size_t len, uint16_t *out_bsize)
{
    if (len < 18) return 0;
    if (hdr[0] != 0x1f || hdr[1] != 0x8b || hdr[2] != 8) return 0;
    if ((hdr[3] & 0x04) == 0) return 0;
    uint16_t xlen = (uint16_t)hdr[10] | ((uint16_t)hdr[11] << 8);
    if ((size_t)12 + xlen > len) return 0;
    size_t pos = 12;
    size_t end = 12 + xlen;
    while (pos + 4 <= end) {
        uint8_t si1 = hdr[pos];
        uint8_t si2 = hdr[pos + 1];
        uint16_t slen = (uint16_t)hdr[pos + 2] | ((uint16_t)hdr[pos + 3] << 8);
        pos += 4;
        if (pos + slen > end) return 0;
        if (si1 == 'B' && si2 == 'C' && slen == 2) {
            if (out_bsize) {
                *out_bsize = (uint16_t)hdr[pos] | ((uint16_t)hdr[pos + 1] << 8);
            }
            return 1;
        }
        pos += slen;
    }
    return 0;
}
#endif

static kd_gz_t *kd_open_zlib_fallback(const char *path, const char *mode)
{
    gzFile gz = gzopen(path, mode);
    if (!gz) return NULL;
    gzbuffer(gz, KD_GZIO_BUF_SIZE);
    kd_gz_t *fp = (kd_gz_t *)calloc(1, sizeof(kd_gz_t));
    if (!fp) {
        gzclose(gz);
        return NULL;
    }
    fp->mode = KD_MODE_ZLIB;
    fp->fd = -1;
    fp->gz = gz;
    return fp;
}

kd_gz_t *kd_gzdopen(int fd, const char *mode)
{
    gzFile gz = gzdopen(fd, mode);
    if (!gz) return NULL;
    gzbuffer(gz, KD_GZIO_BUF_SIZE);
    kd_gz_t *fp = (kd_gz_t *)calloc(1, sizeof(kd_gz_t));
    if (!fp) {
        gzclose(gz);
        return NULL;
    }
    fp->mode = KD_MODE_ZLIB;
    fp->fd = -1;
    fp->gz = gz;
    return fp;
}

kd_gz_t *kd_gzopen(const char *path, const char *mode)
{
    if (!path || !mode) return NULL;
    if (mode[0] != 'r' || strcmp(path, "-") == 0 || kd_gzio_force_zlib()) {
        if (strcmp(path, "-") == 0) {
            return kd_gzdopen(fileno(strstr(mode, "r") ? stdin : stdout), mode);
        }
        return kd_open_zlib_fallback(path, mode);
    }

    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return kd_open_zlib_fallback(path, mode);
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;

    uint8_t probe[64];
    int n_probe = kd_read_exact(fd, probe, sizeof(probe));
    if (n_probe < 0) {
        close(fd);
        return NULL;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return kd_open_zlib_fallback(path, mode);
    }

    if (n_probe < 2 || probe[0] != 0x1f || probe[1] != 0x8b) {
        kd_gz_t *fp = (kd_gz_t *)calloc(1, sizeof(kd_gz_t));
        if (!fp) {
            close(fd);
            return NULL;
        }
        fp->raw_buf = (uint8_t *)malloc(KD_GZIO_BUF_SIZE);
        if (!fp->raw_buf) {
            free(fp);
            close(fd);
            return NULL;
        }
        fp->mode = KD_MODE_PLAIN;
        fp->fd = fd;
        fp->raw_cap = KD_GZIO_BUF_SIZE;
        return fp;
    }

#ifdef HAVE_LIBDEFLATE
    if (kd_is_bgzf_header(probe, (size_t)n_probe, NULL)) {
        struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
        if (d) {
            kd_gz_t *fp = (kd_gz_t *)calloc(1, sizeof(kd_gz_t));
            uint8_t *raw = (uint8_t *)malloc(KD_GZIO_BGZF_MAX_BLOCK + 64);
            uint8_t *out = (uint8_t *)malloc(KD_GZIO_BGZF_MAX_BLOCK);
            if (fp && raw && out) {
                fp->mode = KD_MODE_BGZF;
                fp->fd = fd;
                fp->decomp = d;
                fp->raw_buf = raw;
                fp->raw_cap = KD_GZIO_BGZF_MAX_BLOCK + 64;
                fp->out_buf = out;
                return fp;
            }
            free(out);
            free(raw);
            free(fp);
            libdeflate_free_decompressor(d);
        }
    }

    if ((uint64_t)st.st_size >= 18ULL && (uint64_t)st.st_size <= KD_GZIO_COMP_CAP) {
        size_t comp_len = (size_t)st.st_size;
        uint8_t *comp = (uint8_t *)malloc(comp_len);
        if (comp) {
            int got = kd_read_exact(fd, comp, comp_len);
            if (got == (int)comp_len) {
                uint32_t isize = (uint32_t)comp[comp_len - 4]
                               | ((uint32_t)comp[comp_len - 3] << 8)
                               | ((uint32_t)comp[comp_len - 2] << 16)
                               | ((uint32_t)comp[comp_len - 1] << 24);
                if (isize <= KD_GZIO_UNCOMP_CAP) {
                    size_t out_cap = isize > 0 ? (size_t)isize : 1u;
                    uint8_t *out = (uint8_t *)malloc(out_cap);
                    struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
                    if (out && d) {
                        size_t actual_in = 0, actual_out = 0;
                        enum libdeflate_result res = libdeflate_gzip_decompress_ex(
                            d, comp, comp_len, out, isize, &actual_in, &actual_out);
                        libdeflate_free_decompressor(d);
                        if (res == LIBDEFLATE_SUCCESS && actual_in == comp_len) {
                            free(comp);
                            close(fd);
                            kd_gz_t *fp = (kd_gz_t *)calloc(1, sizeof(kd_gz_t));
                            if (!fp) {
                                free(out);
                                return NULL;
                            }
                            fp->mode = KD_MODE_MEM;
                            fp->fd = -1;
                            fp->mem_buf = out;
                            fp->mem_len = actual_out;
                            return fp;
                        }
                    } else if (d) {
                        libdeflate_free_decompressor(d);
                    }
                    free(out);
                }
            }
            free(comp);
        }
    }
#endif

    close(fd);
    return kd_open_zlib_fallback(path, mode);
}

#ifdef HAVE_LIBDEFLATE
static int kd_bgzf_refill(kd_gz_t *fp)
{
    for (;;) {
        uint8_t hdr[18];
        int got = kd_read_exact(fp->fd, hdr, 12);
        if (got < 0) return -1;
        if (got == 0) {
            fp->eof = 1;
            return 0;
        }
        if (got < 12 || hdr[0] != 0x1f || hdr[1] != 0x8b || hdr[2] != 8 || (hdr[3] & 0x04) == 0) {
            return -1;
        }
        uint16_t xlen = (uint16_t)hdr[10] | ((uint16_t)hdr[11] << 8);
        if ((size_t)12 + xlen > fp->raw_cap) return -1;
        memcpy(fp->raw_buf, hdr, 12);
        if (kd_read_exact(fp->fd, fp->raw_buf + 12, xlen) != (int)xlen) return -1;

        uint16_t bsize = 0;
        if (!kd_is_bgzf_header(fp->raw_buf, (size_t)12 + xlen, &bsize)) return -1;
        size_t block_len = (size_t)bsize + 1u;
        if (block_len <= (size_t)12 + xlen || block_len > fp->raw_cap) return -1;
        size_t rem = block_len - ((size_t)12 + xlen);
        if (kd_read_exact(fp->fd, fp->raw_buf + 12 + xlen, rem) != (int)rem) return -1;

        size_t actual_out = 0;
        enum libdeflate_result res = libdeflate_gzip_decompress(
            fp->decomp, fp->raw_buf, block_len, fp->out_buf, KD_GZIO_BGZF_MAX_BLOCK, &actual_out);
        if (res != LIBDEFLATE_SUCCESS) return -1;
        if (actual_out == 0) continue;
        fp->out_pos = 0;
        fp->out_len = actual_out;
        return 1;
    }
}
#endif

int kd_gzread(kd_gz_t *fp, void *buf, unsigned int len)
{
    if (!fp || !buf) return -1;
    if (len == 0) return 0;

    if (fp->mode == KD_MODE_ZLIB) {
        return gzread(fp->gz, buf, len);
    }

    if (fp->mode == KD_MODE_MEM) {
        size_t avail = fp->mem_len - fp->mem_pos;
        if (avail == 0) return 0;
        size_t take = avail < (size_t)len ? avail : (size_t)len;
        memcpy(buf, fp->mem_buf + fp->mem_pos, take);
        fp->mem_pos += take;
        return (int)take;
    }

    if (fp->mode == KD_MODE_PLAIN) {
        uint8_t *dst = (uint8_t *)buf;
        size_t total = 0;
        while (total < (size_t)len) {
            if (fp->raw_pos < fp->raw_len) {
                size_t avail = fp->raw_len - fp->raw_pos;
                size_t want = (size_t)len - total;
                size_t take = avail < want ? avail : want;
                memcpy(dst + total, fp->raw_buf + fp->raw_pos, take);
                fp->raw_pos += take;
                total += take;
                continue;
            }
            if (fp->eof) break;
            ssize_t r = read(fp->fd, fp->raw_buf, fp->raw_cap);
            if (r < 0) {
                if (errno == EINTR) continue;
                return total > 0 ? (int)total : -1;
            }
            if (r == 0) {
                fp->eof = 1;
                break;
            }
            fp->raw_pos = 0;
            fp->raw_len = (size_t)r;
        }
        return (int)total;
    }

#ifdef HAVE_LIBDEFLATE
    if (fp->mode == KD_MODE_BGZF) {
        uint8_t *dst = (uint8_t *)buf;
        size_t total = 0;
        while (total < (size_t)len) {
            if (fp->out_pos < fp->out_len) {
                size_t avail = fp->out_len - fp->out_pos;
                size_t want = (size_t)len - total;
                size_t take = avail < want ? avail : want;
                memcpy(dst + total, fp->out_buf + fp->out_pos, take);
                fp->out_pos += take;
                total += take;
                continue;
            }
            if (fp->eof) break;
            int rc = kd_bgzf_refill(fp);
            if (rc < 0) return total > 0 ? (int)total : -1;
            if (rc == 0) break;
        }
        return (int)total;
    }
#endif

    return -1;
}

long kd_gzseek(kd_gz_t *fp, long offset, int whence)
{
    if (!fp) return -1;
    if (fp->mode == KD_MODE_ZLIB && fp->gz) {
        return (long)gzseek(fp->gz, (z_off_t)offset, whence);
    }
    return -1;
}

int kd_gzclose(kd_gz_t *fp)
{
    if (!fp) return 0;
    int rc = 0;
    if (fp->mode == KD_MODE_ZLIB && fp->gz) {
        rc = gzclose(fp->gz);
    }
    if (fp->fd >= 0) close(fp->fd);
    free(fp->mem_buf);
    free(fp->raw_buf);
#ifdef HAVE_LIBDEFLATE
    free(fp->out_buf);
    if (fp->decomp) libdeflate_free_decompressor(fp->decomp);
#endif
    free(fp);
    return rc;
}
