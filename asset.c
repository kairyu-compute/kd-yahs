/*********************************************************************************
 * MIT License                                                                   *
 *                                                                               *
 * Copyright (c) 2021 Chenxi Zhou <chnx.zhou@gmail.com>                          *
 *                                                                               *
 * Permission is hereby granted, free of charge, to any person obtaining a copy  *
 * of this software and associated documentation files (the "Software"), to deal *
 * in the Software without restriction, including without limitation the rights  *
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell     *
 * copies of the Software, and to permit persons to whom the Software is         *
 * furnished to do so, subject to the following conditions:                      *
 *                                                                               *
 * The above copyright notice and this permission notice shall be included in    *
 * all copies or substantial portions of the Software.                           *
 *                                                                               *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR    *
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,      *
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE   *
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER        *
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, *
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE *
 * SOFTWARE.                                                                     *
 *********************************************************************************/

/********************************** Revision History *****************************
 *                                                                               *
 * 02/09/21 - Chenxi Zhou: Created                                               *
 *                                                                               *
 *********************************************************************************/
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#include <ctype.h>
#include <unistd.h>
#include <zlib.h>
#include <sys/resource.h>
#include <sys/time.h>

#include <sys/stat.h>
#include "kseq.h"

#include "asset.h"
#include "kd_budget.h"
#include "kd_gzio.h"

KSTREAM_INIT(kd_gz_t*, kd_gzread, kd_gzseek, BUFF_SIZE)

void *kopen(const char *fn, int *_fd);
int kclose(void *a);

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

double cputime(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
    return r.ru_utime.tv_sec + r.ru_stime.tv_sec + 1e-6 * (r.ru_utime.tv_usec + r.ru_stime.tv_usec);
}

#ifdef __linux__
void liftrlimit()
{
    struct rlimit r;
    getrlimit(RLIMIT_AS, &r);
    r.rlim_cur = r.rlim_max;
    setrlimit(RLIMIT_AS, &r);
}
#else
void liftrlimit() {}
#endif

long peakrss(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
#ifdef __linux__
    return r.ru_maxrss * 1024;
#else
    return r.ru_maxrss;
#endif
}

double realtime(void)
{
    struct timeval tp;
    gettimeofday(&tp, NULL);
    return tp.tv_sec + tp.tv_usec * 1e-6;
}

#if (defined __APPLE__ && defined __MACH__) || defined __FreeBSD__ || defined __NetBSD__ || defined __OpenBSD__
#include <sys/sysctl.h>
#endif

long physmem_total(void)
{
    kd_yahs_host_mem_t host;
    kd_yahs_detect_host_memory(&host);
    if (host.has_cgroup_limit && (host.total_bytes == 0 || host.cgroup_limit_bytes < host.total_bytes)) {
        return (long)host.cgroup_limit_bytes;
    }
    return (long)host.total_bytes;
}

long physmem_avail(void)
{
    kd_yahs_host_mem_t host;
    kd_yahs_detect_host_memory(&host);
    uint64_t avail = host.available_bytes;
    if (host.has_cgroup_limit && (avail == 0 || host.cgroup_limit_bytes < avail)) {
        avail = host.cgroup_limit_bytes;
    }
    return (long)avail;
}

void ram_limit(long *total, long *avail)
{
    long t, a, a1;
    struct rlimit lim;
    getrlimit(RLIMIT_RSS, &lim);
    a = (lim.rlim_cur == RLIM_INFINITY) ? -1 : (long) lim.rlim_cur;
    getrlimit(RLIMIT_AS, &lim);
    if (lim.rlim_cur != RLIM_INFINITY) {
        a = (a > 0) ? MIN(a, (long) lim.rlim_cur) : (long) lim.rlim_cur;
    }
    a1 = physmem_avail();
    a = (a > 0 && a1 > 0) ? MIN(a, a1) : (a1 > 0 ? a1 : a);
    t = physmem_total();
    *avail = a;
    *total = t;
}

int file_copy(char *fin, char *fout)
{
    FILE *fptr1, *fptr2;
    int c;
    fptr1 = fopen(fin, "r");
    fptr2 = fopen(fout, "w");
    c = fgetc(fptr1);
    while (c != EOF) {
        fputc(c, fptr2);
        c = fgetc(fptr1);
    }
    fclose(fptr1);
    fclose(fptr2);
    return 0;
}

int8_t is_read_pair(const char *rname0, const char *rname1)
{
    int n = strlen(rname0);
    if (n == 0 || n != strlen(rname1))
          return 0;
    if (!strcmp(rname0, rname1) || 
            (n > 2 &&
             !strncmp(rname0, rname1, n - 1) &&
             rname0[n - 2] == '/' &&
             rname1[n - 2] == '/' &&
             rname0[n - 1] != rname1[n - 1]))
        return 1;
    return 0;
}

uint32_t div_ceil(uint64_t x, uint32_t y)
{
    uint64_t b = (MAX(x, 1) - 1) / y;
    assert(b < UINT32_MAX);
    return 1 + b;
}

uint64_t linear_scale(uint64_t g, int *scale, uint64_t max_g)
{
    int s;
    s = 0;
    while (g > max_g) {
        ++s;
        g >>= 1;
    }
    
    *scale = s;
    return g;
}

void write_bin_header(FILE *fo)
{
    int64_t magic_number = BIN_H;
    int64_t bin_version = BIN_V;
    magic_number |= bin_version;
    fwrite(&magic_number, sizeof(int64_t), 1, fo);
}

int is_valid_bin_header(int64_t n)
{
    int64_t magic_number = BIN_H;
    int64_t bin_version = BIN_V;
    magic_number |= bin_version;
    return n == magic_number;
}

void bin_fread_error()
{
    fprintf(stderr, "[E::%s] error reading binary file\n", __func__);
    exit(EXIT_FAILURE);
}

int strcmp_case_insensitive(const char *s1, const char *s2)
{
    const unsigned char *p1 = (const unsigned char *) s1;
    const unsigned char *p2 = (const unsigned char *) s2;
    int result;
    if (p1 == p2)
        return 0;
    while ((result = tolower (*p1) - tolower(*p2++)) == 0)
        if (*p1++ == '\0')
            break;
    return result;
}

void positive_or_die(int num)
{
    if (num <= 0 ) {
        fprintf(stderr, "[E::%s] nonpositive numeric error: %d\n", __func__, num);
        exit(EXIT_FAILURE);
    }
}

int is_empty_line(char *line)
{
    while (isspace(*line))
        line++;
    if(*line == '\0')
        return 1;
    return 0;
}

static kstring_t *kstring_init(int size)
{
    kstring_t *str;
    str = (kstring_t *) calloc(1, sizeof(kstring_t));
    str->m = size;
    str->s = (char *) malloc(sizeof(char) * size);
    return str;
}

static void kstring_destroy(kstring_t *str)
{
    if (!str) return;
    free(str->s);
    free(str);
}

iostream_t *iostream_open(const char *spath)
{
    iostream_t *iostream;
    iostream = (iostream_t *) calloc(1, sizeof(iostream_t));
    if (iostream == NULL)
        return NULL;
    iostream->fd = -1;

    struct stat st;
    if (spath != NULL && strcmp(spath, "-") != 0 && spath[0] != '<' &&
        strstr(spath, "://") == NULL && stat(spath, &st) == 0 && S_ISREG(st.st_mode)) {
        iostream->fp = kd_gzopen(spath, "r");
        if (iostream->fp == NULL) {
            free(iostream);
            return NULL;
        }
        iostream->koaux = NULL;
    } else {
        iostream->koaux = kopen(spath, &iostream->fd);
        if (iostream->koaux == 0) {
            free(iostream);
            return NULL;
        }
        iostream->fp = kd_gzdopen(iostream->fd, "r");
        if (iostream->fp == NULL) {
            kclose(iostream->koaux);
            free(iostream);
            return NULL;
        }
    }
    iostream->stream = ks_init(iostream->fp);
    iostream->buffer = kstring_init(BUFF_SIZE);

    return iostream;
}

void iostream_close(iostream_t *iostream)
{
    if (!iostream) return;
    ks_destroy(iostream->stream);
    kstring_destroy(iostream->buffer);
    kd_gzclose(iostream->fp);
    if (iostream->koaux) kclose(iostream->koaux);
    free(iostream);
}

char *iostream_getline(iostream_t *iostream)
{
    int len;
    kstring_t *buffer;
    buffer = (kstring_t *) (iostream->buffer);
    len = ks_getuntil(iostream->stream, KS_SEP_LINE, buffer, 0);
    if (len >= 0) {
        iostream->nline += 1;
        return buffer->s;
    }
    return NULL;
}

#ifdef IOSTREAM_MAIN
int main(int argc, char *argv[])
{
    iostream_t *iostream = iostream_open(argv[1]);
    if (iostream == NULL) {
        fprintf(stdout, "[E::%s] cannot open file %s to read\n", __func__, argv[1]);
        exit (1);
    }
    char *line;
    while ((line = iostream_getline(iostream)) != NULL)
        fprintf(stdout, "[I::%s] Line %9ld: %s\n", __func__, iostream->nline, line);
    iostream_close(iostream);
}

#endif
