#define _GNU_SOURCE
#include "wstore_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

long wstore_record_size(int32_t nsamp)
{
    return (long)sizeof(TRACE2_HEADER) + (long)nsamp * 4L;
}

int wstore_pread_full(int fd, void *buf, size_t n, int64_t offset)
{
    uint8_t *p = (uint8_t *)buf;
    size_t   done = 0;

    if (fd < 0 || (!buf && n > 0) || offset < 0) return -1;
    while (done < n) {
        ssize_t r = pread(fd, p + done, n - done, (off_t)(offset + (int64_t)done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;   /* EOF prematuro */
        done += (size_t)r;
    }
    return 0;
}

int wstore_pwrite_full(int fd, const void *buf, size_t n, int64_t offset)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t         done = 0;

    if (fd < 0 || (!buf && n > 0) || offset < 0) return -1;
    while (done < n) {
        ssize_t r = pwrite(fd, p + done, n - done, (off_t)(offset + (int64_t)done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        done += (size_t)r;
    }
    return 0;
}

static int host_is_le(void)
{
    uint16_t u = 1;
    return *((const uint8_t *)&u) == 1;
}

static void swap32_ip(void *p)
{
    uint32_t u;
    memcpy(&u, p, 4);
    u = __builtin_bswap32(u);
    memcpy(p, &u, 4);
}

static void swap64_ip(void *p)
{
    uint64_t u;
    memcpy(&u, p, 8);
    u = __builtin_bswap64(u);
    memcpy(p, &u, 8);
}

int wstore_datatype_info(const char dt[3], int *is_int, int *need_swap)
{
    int le = host_is_le();
    int ii = 0, sw = 0, esz = 0;

    if (dt) {
        if      (memcmp(dt, "i4", 2) == 0) { esz = 4; ii = 1; sw = !le; }
        else if (memcmp(dt, "s4", 2) == 0) { esz = 4; ii = 1; sw =  le; }
        else if (memcmp(dt, "i2", 2) == 0) { esz = 2; ii = 1; sw = !le; }
        else if (memcmp(dt, "s2", 2) == 0) { esz = 2; ii = 1; sw =  le; }
        else if (memcmp(dt, "f4", 2) == 0) { esz = 4; ii = 0; sw = !le; }
        else if (memcmp(dt, "t4", 2) == 0) { esz = 4; ii = 0; sw =  le; }
        else if (memcmp(dt, "f8", 2) == 0) { esz = 8; ii = 0; sw = !le; }
        else if (memcmp(dt, "t8", 2) == 0) { esz = 8; ii = 0; sw =  le; }
    }
    if (is_int)    *is_int = ii;
    if (need_swap) *need_swap = sw;
    return esz;
}

void wstore_swap_header(TRACE2_HEADER *h)
{
    if (!h) return;
    swap32_ip(&h->pinno);
    swap32_ip(&h->nsamp);
    swap64_ip(&h->starttime);
    swap64_ip(&h->endtime);
    swap64_ip(&h->samprate);
}

int wstore_header_valid(const TRACE2_HEADER *h)
{
    char day[16];

    if (!h) return 0;
    if (h->nsamp <= 0 || h->nsamp > WSTORE_MAX_NSAMP) return 0;
    if (!isfinite(h->starttime) || !isfinite(h->samprate)) return 0;
    if (h->samprate <= 0.0 || h->samprate > 100000.0) return 0;
    if (wstore_day_of(h->starttime, day, sizeof(day)) != 0) return 0;
    return 1;
}

int wstore_read_record(int fd, int64_t offset, TRACE2_HEADER *h, int32_t **samples)
{
    int32_t *s;
    size_t   nbytes;

    if (!h || !samples || offset < 0) return -1;
    if (wstore_pread_full(fd, h, sizeof(*h), offset) != 0) return -1;
    if (!wstore_header_valid(h)) return -1;

    nbytes = (size_t)h->nsamp * sizeof(int32_t);
    s = (int32_t *)malloc(nbytes);
    if (!s) return -1;
    if (wstore_pread_full(fd, s, nbytes, offset + (int64_t)sizeof(*h)) != 0) {
        free(s);
        return -1;
    }
    *samples = s;
    return 0;
}

int wstore_normalize_samples(const TRACE2_HEADER *h, const void *raw, int32_t **out)
{
    int32_t       *s;
    const uint8_t *p = (const uint8_t *)raw;
    int            is_int = 0, need_swap = 0, esz;

    if (!h || !raw || !out) return -1;
    if (h->nsamp <= 0 || h->nsamp > WSTORE_MAX_NSAMP) return -1;

    esz = wstore_datatype_info(h->datatype, &is_int, &need_swap);
    if (esz == 0 || !is_int) return 1;   /* datatype no soportado */

    s = (int32_t *)malloc((size_t)h->nsamp * sizeof(int32_t));
    if (!s) return -1;

    if (esz == 4) {
        if (!need_swap) {
            memcpy(s, raw, (size_t)h->nsamp * sizeof(int32_t));
        } else {
            for (int i = 0; i < h->nsamp; i++) {
                uint32_t u;
                memcpy(&u, p + (size_t)i * 4, 4);
                u = __builtin_bswap32(u);
                s[i] = (int32_t)u;
            }
        }
    } else {   /* esz == 2 */
        if (!need_swap) {
            for (int i = 0; i < h->nsamp; i++) {
                int16_t v;
                memcpy(&v, p + (size_t)i * 2, 2);
                s[i] = (int32_t)v;
            }
        } else {
            for (int i = 0; i < h->nsamp; i++) {
                uint16_t u;
                memcpy(&u, p + (size_t)i * 2, 2);
                u = (uint16_t)((u >> 8) | (u << 8));
                s[i] = (int32_t)(int16_t)u;
            }
        }
    }
    *out = s;
    return 0;
}

int wstore_normalize_packet(TRACE2_HEADER *h, const void *raw, size_t raw_bytes, int32_t **out)
{
    int is_int = 0, need_swap = 0, esz, r;

    if (!h || !raw || !out) return -1;
    esz = wstore_datatype_info(h->datatype, &is_int, &need_swap);
    if (esz == 0) return -1;
    if (need_swap) wstore_swap_header(h);
    if (!is_int) return 1;
    if (!wstore_header_valid(h)) return -1;
    if ((size_t)h->nsamp * (size_t)esz > raw_bytes) return -1;

    r = wstore_normalize_samples(h, raw, out);
    if (r != 0) return r;
    memcpy(h->datatype, "i4", 3);
    return 0;
}

int wstore_append_record(FILE *seg, int64_t at, const TRACE2_HEADER *h,
                         const int32_t *samples, int64_t *new_size)
{
    if (!seg || !h) return -1;
    if (fseeko(seg, (off_t)at, SEEK_SET) != 0) return -1;
    if (fwrite(h, sizeof(*h), 1, seg) != 1) return -1;
    if (h->nsamp > 0) {
        if (!samples) return -1;
        if (fwrite(samples, sizeof(int32_t), (size_t)h->nsamp, seg) != (size_t)h->nsamp)
            return -1;
    }
    if (new_size) *new_size = at + wstore_record_size(h->nsamp);
    return 0;
}

static int norm_tok(const char *in, size_t max_in, char *out, size_t out_cap, int is_loc)
{
    const char *p = in;
    size_t      len = 0, i;

    if (in) len = strnlen(in, max_in);
    while (len > 0 && (*p == ' ' || *p == '\t')) { p++; len--; }
    while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;

    if (is_loc && (len == 0 || (len == 2 && p[0] == '-' && p[1] == '-'))) {
        if (out_cap < 3) return -1;
        memcpy(out, "--", 3);
        return 0;
    }
    if (len == 0 || len >= out_cap) return -1;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c <= ' ' || c >= 0x7f || c == '/' || c == '\\' || c == '.') return -1;
    }
    memcpy(out, p, len);
    out[len] = '\0';
    return 0;
}

int wstore_norm_scnl_n(const char *sta_in, size_t max_sta,
                       const char *net_in, size_t max_net,
                       const char *loc_in, size_t max_loc,
                       const char *chan_in, size_t max_chan,
                       char sta[8], char net[10], char loc[4], char chan[8])
{
    if (!sta || !net || !loc || !chan) return -1;
    if (norm_tok(sta_in,  max_sta,  sta,  8,  0) != 0) return -1;
    if (norm_tok(net_in,  max_net,  net,  10, 0) != 0) return -1;
    if (norm_tok(loc_in,  max_loc,  loc,  4,  1) != 0) return -1;
    if (norm_tok(chan_in, max_chan, chan, 8,  0) != 0) return -1;
    return 0;
}

int wstore_scnl_dir(char *buf, size_t n, const char *root, const char *sta,
                    const char *net, const char *loc, const char *chan)
{
    char s_sta[8], s_net[10], s_loc[4], s_chan[8];
    int  r;

    if (!buf || !root || !root[0] || !sta || !net || !chan) return -1;
    if (wstore_norm_scnl_n(sta, 7, net, 9, loc, 3, chan, 7,
                           s_sta, s_net, s_loc, s_chan) != 0)
        return -1;
    r = snprintf(buf, n, "%s/%s.%s.%s.%s", root, s_net, s_sta, s_loc, s_chan);
    return (r > 0 && (size_t)r < n) ? 0 : -1;
}

int wstore_day_of(double t_epoch, char *out, size_t n)
{
    time_t    tt;
    struct tm tm;
    int       y;

    if (!out || n < 9 || !isfinite(t_epoch)) return -1;
    /* Rango UTC 1900-01-01..2200-01-01: garantiza 4 digitos y evita UB en cast. */
    if (t_epoch < -2208988800.0 || t_epoch > 7258118400.0) return -1;
    tt = (time_t)floor(t_epoch);
    if (!gmtime_r(&tt, &tm)) return -1;
    y = tm.tm_year + 1900;
    if (y < 1900 || y > 2200) return -1;
    snprintf(out, n, "%04d%02d%02d", y, tm.tm_mon + 1, tm.tm_mday);
    return 0;
}

int wstore_parse_seg_name(const char *name, time_t *day_utc)
{
    int       i, y, mo, d;
    struct tm ft, chk;
    time_t    day;

    if (!name || strlen(name) != 11 || strcmp(name + 8, ".ws") != 0) return -1;
    for (i = 0; i < 8; i++)
        if (name[i] < '0' || name[i] > '9') return -1;
    if (sscanf(name, "%4d%2d%2d", &y, &mo, &d) != 3) return -1;

    memset(&ft, 0, sizeof(ft));
    ft.tm_year = y - 1900;
    ft.tm_mon  = mo - 1;
    ft.tm_mday = d;
    day = timegm(&ft);
    if (!gmtime_r(&day, &chk)) return -1;
    if (chk.tm_year + 1900 != y || chk.tm_mon + 1 != mo || chk.tm_mday != d) return -1;
    if (day_utc) *day_utc = day;
    return 0;
}

int wstore_seg_overlaps(const char *name, double t0, double t1)
{
    time_t ds;
    double a, b;

    if (!isfinite(t0) || !isfinite(t1) || t1 < t0) return 0;
    if (wstore_parse_seg_name(name, &ds) != 0) return 0;
    a = (double)ds;
    b = a + 86400.0;
    return (a <= t1 && b >= t0);
}

int wstore_mkdir_p(const char *path)
{
    char  tmp[1400];
    char *p;
    int   r;

    if (!path || !path[0]) return -1;
    r = snprintf(tmp, sizeof(tmp), "%s", path);
    if (r <= 0 || (size_t)r >= sizeof(tmp)) return -1;
    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (tmp[0] && mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}
