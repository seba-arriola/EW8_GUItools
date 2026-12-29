/* Trazas en vivo: TYPE_TRACEBUF2 -> buffer circular int32 por SCNL.
 *
 * Copia la maquinaria de csntvp_data.c:241-329 (indice absoluto temporal,
 * relleno de huecos con INT_MAX, buffer dimensionado por la tasa real con tope
 * de 120 min) y corrige:
 *   - `nsamp` se acota a las muestras que el mensaje REALMENTE trae;
 *   - una estacion no listada se ignora (no crea pistas fantasma);
 *   - emparejamiento por SCNL completo (STA, CHAN, NET y LOC normalizado);
 *   - normalizacion big-endian ("s2"/"s4"/"t4") via WaveMsg2MakeLocal;
 *   - indexacion entera por paquete con llround y tasa estabilizada frente a
 *     micro-jitter de Blockette 100, sin pisar la ultima muestra al rellenar
 *     huecos.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tvq_capi.h"
#include "tvq_internal.h"

double tvq_now_epoch(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void extract_hdr_str(char *dst, size_t dst_sz, const char *src,
                            size_t src_max)
{
    size_t n = 0;

    if (!dst || dst_sz == 0)
        return;
    while (src && n < src_max && src[n] != '\0' && src[n] != ' ')
        n++;
    if (n >= dst_sz)
        n = dst_sz - 1;
    if (n > 0)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static int loc_is_null(const char *loc)
{
    return (!loc || loc[0] == '\0' || strcmp(loc, "--") == 0 ||
            strcmp(loc, "  ") == 0);
}

static int loc_matches(const char *a, const char *b)
{
    if (loc_is_null(a) && loc_is_null(b))
        return 1;
    return (a && b && strcmp(a, b) == 0);
}

static int is_host_little_endian(void)
{
    uint16_t one = 1;
    return *((const uint8_t *)&one) == 1;
}

static uint16_t bswap16_u(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t bswap32_u(uint32_t v)
{
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

static uint64_t bswap64_u(uint64_t v)
{
    return ((v & 0x00000000000000FFULL) << 56) |
           ((v & 0x000000000000FF00ULL) << 40) |
           ((v & 0x0000000000FF0000ULL) << 24) |
           ((v & 0x00000000FF000000ULL) << 8)  |
           ((v & 0x000000FF00000000ULL) >> 8)  |
           ((v & 0x0000FF0000000000ULL) >> 24) |
           ((v & 0x00FF000000000000ULL) >> 40) |
           ((v & 0xFF00000000000000ULL) >> 56);
}

static void swap_trace2_header(TRACE2_HEADER *h)
{
    uint32_t u32;
    uint64_t u64;

    memcpy(&u32, &h->pinno, 4);     u32 = bswap32_u(u32); memcpy(&h->pinno, &u32, 4);
    memcpy(&u32, &h->nsamp, 4);     u32 = bswap32_u(u32); memcpy(&h->nsamp, &u32, 4);
    memcpy(&u64, &h->starttime, 8); u64 = bswap64_u(u64); memcpy(&h->starttime, &u64, 8);
    memcpy(&u64, &h->endtime, 8);   u64 = bswap64_u(u64); memcpy(&h->endtime, &u64, 8);
    memcpy(&u64, &h->samprate, 8);  u64 = bswap64_u(u64); memcpy(&h->samprate, &u64, 8);
}

static int is_big_endian_dtype(const char *dt)
{
    return (strcmp(dt, "s2") == 0 || strcmp(dt, "s4") == 0 ||
            strcmp(dt, "t4") == 0 || strcmp(dt, "t8") == 0);
}

static int is_little_endian_dtype(const char *dt)
{
    return (strcmp(dt, "i2") == 0 || strcmp(dt, "i4") == 0 ||
            strcmp(dt, "f4") == 0 || strcmp(dt, "f8") == 0);
}

static int read_sample_at(const char *datatype, const char *pdata, int idx,
                          int need_swap, int32_t *out)
{
    if (strcmp(datatype, "i2") == 0 || strcmp(datatype, "s2") == 0) {
        uint16_t raw;
        int16_t v;
        memcpy(&raw, pdata + (size_t)idx * 2, 2);
        if (need_swap)
            raw = bswap16_u(raw);
        memcpy(&v, &raw, 2);
        *out = v;
        return 0;
    }
    if (strcmp(datatype, "i4") == 0 || strcmp(datatype, "s4") == 0) {
        uint32_t raw;
        int32_t v;
        memcpy(&raw, pdata + (size_t)idx * 4, 4);
        if (need_swap)
            raw = bswap32_u(raw);
        memcpy(&v, &raw, 4);
        *out = v;
        return 0;
    }
    if (strcmp(datatype, "f4") == 0 || strcmp(datatype, "t4") == 0) {
        uint32_t raw;
        float v;
        memcpy(&raw, pdata + (size_t)idx * 4, 4);
        if (need_swap)
            raw = bswap32_u(raw);
        memcpy(&v, &raw, 4);
        if (!isfinite(v)) {
            *out = 0;
            return 0;
        }
        if (v >= 2147483520.0f)
            *out = TVQ_GAP - 1;
        else if (v <= -2147483520.0f)
            *out = INT32_MIN;
        else
            *out = (int32_t)llround((double)v);
        return 0;
    }
    if (strcmp(datatype, "f8") == 0 || strcmp(datatype, "t8") == 0) {
        uint64_t raw;
        double v;
        memcpy(&raw, pdata + (size_t)idx * 8, 8);
        if (need_swap)
            raw = bswap64_u(raw);
        memcpy(&v, &raw, 8);
        if (!isfinite(v)) {
            *out = 0;
            return 0;
        }
        if (v >= 2147483646.0)
            *out = TVQ_GAP - 1;
        else if (v <= -2147483648.0)
            *out = INT32_MIN;
        else
            *out = (int32_t)llround(v);
        return 0;
    }
    *out = 0;
    return -1;
}

static int bytes_per_sample(const char *datatype)
{
    if (strcmp(datatype, "i2") == 0 || strcmp(datatype, "s2") == 0)
        return 2;
    if (strcmp(datatype, "f8") == 0 || strcmp(datatype, "t8") == 0)
        return 8;
    return 4;
}

static int ensure_buffer(TvqStation *s, double rate)
{
    int rate_int = (int)(rate + 0.5);
    double snapped;
    long want;

    if (rate_int < 1)
        rate_int = 1;
    if (rate_int > TVQ_MAX_SAMP_RATE)
        rate_int = TVQ_MAX_SAMP_RATE;

    snapped = (fabs(rate - (double)rate_int) < 1e-2) ? (double)rate_int : rate;
    want = (long)TVQ_MAX_MINUTES * 60L * (long)rate_int;

    if (s->circ && s->circ_size == want && s->rate > 0.0 &&
        fabs(snapped - s->rate) <= 1e-3 * s->rate) {
        /* Mantener s->rate fijo evita saltos de miles de muestras cuando
         * Blockette 100 fluctua en partes por millon entre paquetes. */
        return 0;
    }

    {
        int32_t *nb = (int32_t *)realloc(s->circ, (size_t)want * sizeof(int32_t));

        if (!nb)
            return -1;
        s->circ = nb;
        s->circ_size = want;
        s->rate = snapped;
        for (long k = 0; k < want; k++)
            s->circ[k] = TVQ_GAP;
        s->last_abs = 0;
        s->has_data = 0;
        s->cache.proc_valid = 0;
        s->cache.env_valid = 0;
    }
    return 0;
}

static int ingest_into_station(TvqCore *c, TvqStation *s, double rate,
                               double t_start, const char *datatype,
                               const char *pdata, int nsamp, int need_swap,
                               double now_wall)
{
    int64_t abs_start, abs_end;

    if (ensure_buffer(s, rate) != 0) {
        tvq_logf("csntvpQT: sin memoria para %s (%d muestras/s)\n", s->sta,
                 (int)(rate + 0.5));
        return 0;
    }

    /* Si la estacion ya opera en tiempo real, descartar paquetes con salto
     * absurdo al futuro que congelarian s->last_abs. */
    if (s->has_data && s->rate > 0.0) {
        double prev_last_t = (double)s->last_abs / s->rate;
        if (fabs(now_wall - prev_last_t) <= TVQ_MAX_REALTIME_SKEW &&
            t_start > now_wall + 300.0) {
            return 0;
        }
    }

    abs_start = (int64_t)llround(t_start * s->rate);
    abs_end   = abs_start + (int64_t)nsamp - 1;

    /* Hueco real entre s->last_abs + 1 y abs_start - 1 (sin pisar s->last_abs). */
    if (s->has_data && abs_start > s->last_abs + 1) {
        int64_t fill_start = s->last_abs + 1;
        int64_t gap = abs_start - fill_start;

        if (gap > s->circ_size) {
            fill_start = abs_start - s->circ_size;
            gap = s->circ_size;
        }
        for (int64_t g = 0; g < gap; g++) {
            int idx = TVQ_CIRC_IDX(fill_start + g, s->circ_size);

            s->circ[idx] = TVQ_GAP;
        }
        if (s->cache.proc_valid && (abs_start - 1) >= s->cache.proc_abs_start) {
            s->cache.proc_valid = 0;
            c->env_dirty = 1;
        }
    }

    for (int k = 0; k < nsamp; k++) {
        int32_t x = 0;
        int64_t abs_idx = abs_start + (int64_t)k;
        int idx;

        if (read_sample_at(datatype, pdata, k, need_swap, &x) != 0) {
            if (!c->warned_datatype) {
                c->warned_datatype = 1;
                tvq_logf("csntvpQT: datatype <%s> no soportado, leo int32\n",
                         datatype);
            }
            memcpy(&x, pdata + (size_t)k * sizeof(int32_t), sizeof(int32_t));
        }
        if (x == TVQ_GAP)
            x = TVQ_GAP - 1;
        idx = TVQ_CIRC_IDX(abs_idx, s->circ_size);
        s->circ[idx] = x;
    }

    if (!s->has_data || abs_end > s->last_abs)
        s->last_abs = abs_end;

    if (s->cache.proc_valid) {
        if (abs_start <= s->cache.proc_abs_end &&
            abs_end >= s->cache.proc_abs_start) {
            s->cache.proc_valid = 0;
            c->env_dirty = 1;
        }
    } else {
        c->env_dirty = 1;
    }

    {
        const int was_empty = !s->has_data;
        double pkt_end = t_start + (double)(nsamp - 1) / s->rate;

        s->has_data = 1;
        s->last_packet_wall = now_wall;
        c->last_data_wall = now_wall;
        if (was_empty && c->hide_empty)
            c->changed |= TVQ_CH_STATIONS | TVQ_CH_TRACES;

        /* Seguimiento de reloj en playback historico (> 24 h de desfase). */
        if (fabs(now_wall - pkt_end) > TVQ_MAX_REALTIME_SKEW) {
            if (c->latest_t <= 0.0 ||
                fabs(now_wall - c->latest_t) <= TVQ_MAX_REALTIME_SKEW ||
                pkt_end > c->latest_t) {
                c->latest_t = pkt_end;
            }
        }
    }

    if (!c->logged_first_trace) {
        c->logged_first_trace = 1;
        tvq_logf("csntvpQT: primera traza %s.%s.%s.%s a %.1f Hz\n", s->sta,
                 s->chan, s->net, s->loc, s->rate);
    }
    return 1;
}

int tvq_core_ingest_trace(TvqCore *c, const char *msg, int len)
{
    TRACE2_HEADER h;
    char sta[16], chan[16], net[16], loc[16], datatype[3];
    double rate, t_start, now_wall;
    const char *pdata;
    int bps, avail, nsamp, need_swap = 0, ingested = 0;

    if (!c || !msg || len < (int)sizeof(TRACE2_HEADER))
        return 0;

    memcpy(&h, msg, sizeof h);
    extract_hdr_str(datatype, sizeof datatype, h.datatype, sizeof h.datatype);

    if ((is_host_little_endian() && is_big_endian_dtype(datatype)) ||
        (!is_host_little_endian() && is_little_endian_dtype(datatype))) {
        need_swap = 1;
        swap_trace2_header(&h);
    }

    if (h.nsamp <= 0 || !isfinite(h.starttime) || h.starttime <= 0.0 ||
        !isfinite(h.samprate)) {
        return 0;
    }

    extract_hdr_str(sta, sizeof sta, h.sta, sizeof h.sta);
    extract_hdr_str(chan, sizeof chan, h.chan, sizeof h.chan);
    extract_hdr_str(net, sizeof net, h.net, sizeof h.net);
    extract_hdr_str(loc, sizeof loc, h.loc, sizeof h.loc);

    rate = h.samprate;
    if (rate <= 0.0)
        rate = 20.0;
    if (rate > (double)TVQ_MAX_SAMP_RATE)
        rate = (double)TVQ_MAX_SAMP_RATE;

    bps = bytes_per_sample(datatype);
    pdata = msg + sizeof(TRACE2_HEADER);
    avail = (len - (int)sizeof(TRACE2_HEADER)) / bps;
    nsamp = (h.nsamp < avail) ? h.nsamp : avail;
    if (nsamp <= 0)
        return 0;

    t_start = h.starttime;
    now_wall = tvq_now_epoch();

    for (int i = 0; i < c->n_sta; i++) {
        if (strcmp(c->sta[i].sta, sta) == 0 &&
            strcmp(c->sta[i].chan, chan) == 0 &&
            strcmp(c->sta[i].net, net) == 0 &&
            loc_matches(c->sta[i].loc, loc)) {
            if (ingest_into_station(c, &c->sta[i], rate, t_start, datatype,
                                    pdata, nsamp, need_swap, now_wall))
                ingested = 1;
        }
    }

    return ingested;
}
