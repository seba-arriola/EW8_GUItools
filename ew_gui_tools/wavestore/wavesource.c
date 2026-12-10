#define _GNU_SOURCE
#include "wavesource.h"
#include "wstore.h"
#include "wstore_internal.h"
#include "trace_buf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WSRC_MAX_TRACE 200000

typedef struct {
    char    sta[8], net[10], chan[8], loc[4];
    double  start, rate;
    int64_t offset;
    int     nsamp;
} WsTraceEnt;

struct WaveSource {
    WaveSrcCfg cfg;
    char       store_root[512];
    char       trace_path[512];
    FILE      *traces;
    WsTraceEnt *idx;
    long       nidx;
    WStore    *store;
};

static void scnl_copy(char *dst, size_t dsz, const char *src)
{
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, dsz, "%s", src);
}

static int scnl_match(const char *a, const char *b)
{
    if (!b || !b[0]) return 1;
    if (strcmp(b, "--") == 0 && (a[0] == '\0' || strcmp(a, "--") == 0)) return 1;
    return strcmp(a, b) == 0;
}

/* ------------------------------ traces ------------------------------ */

static int trace_index(WaveSource *w)
{
    TRACE2_HEADER head;
    off_t         offset;
    int           cap = 1024;

    w->idx = (WsTraceEnt *)malloc((size_t)cap * sizeof(WsTraceEnt));
    w->nidx = 0;
    if (!w->idx) return -1;

    rewind(w->traces);
    for (;;) {
        offset = ftello(w->traces);
        if (offset < 0) break;
        if (fread(&head, sizeof(TRACE2_HEADER), 1, w->traces) != 1) break;
        if (head.nsamp <= 0 || head.nsamp > WSRC_MAX_TRACE) break;
        if (!isfinite(head.starttime) || !isfinite(head.samprate) || head.samprate <= 0.0)
            break;
        offset += (off_t)sizeof(TRACE2_HEADER);
        if (fseeko(w->traces, (off_t)head.nsamp * (off_t)sizeof(int32_t), SEEK_CUR) != 0)
            break;

        if (w->nidx >= cap) {
            WsTraceEnt *ni;
            cap *= 2;
            ni = (WsTraceEnt *)realloc(w->idx, (size_t)cap * sizeof(WsTraceEnt));
            if (!ni) return -1;
            w->idx = ni;
        }
        {
            WsTraceEnt *e = &w->idx[w->nidx++];
            scnl_copy(e->sta, sizeof(e->sta), head.sta);
            scnl_copy(e->net, sizeof(e->net), head.net);
            scnl_copy(e->chan, sizeof(e->chan), head.chan);
            scnl_copy(e->loc, sizeof(e->loc), head.loc);
            e->start = head.starttime;
            e->nsamp = head.nsamp;
            e->offset = (int64_t)offset;
            e->rate = head.samprate;
        }
    }
    return 0;
}

static int trace_get(WaveSource *w, const char *sta, const char *net, const char *chan,
                    const char *loc, double t0, double t1, WaveTrace *out)
{
    long     total = 0, i, maxsamp = 0;
    int32_t *buf;
    double   dt = 0.0;
    int      fd;

    if (!isfinite(t0) || !isfinite(t1) || t1 < t0) return -1;
    fd = fileno(w->traces);
    if (fd < 0) return -1;

    for (i = 0; i < w->nidx; i++) {
        WsTraceEnt *e = &w->idx[i];
        double     endt;
        if (!scnl_match(e->sta, sta) || !scnl_match(e->net, net) ||
            !scnl_match(e->chan, chan) || !scnl_match(e->loc, loc)) continue;
        endt = e->start + (e->nsamp > 1 ? (double)(e->nsamp - 1) / e->rate : 0.0);
        if (endt < t0 || e->start > t1) continue;
        total += e->nsamp;
        if (e->nsamp > maxsamp) maxsamp = e->nsamp;
        if (dt == 0.0) dt = 1.0 / e->rate;
    }
    if (total == 0) return -1;

    out->x = (double *)malloc((size_t)total * sizeof(double));
    if (!out->x) return -1;
    out->dt = dt;
    out->samprate = 1.0 / dt;
    out->n = 0;

    buf = (int32_t *)malloc((size_t)maxsamp * sizeof(int32_t));
    if (!buf) { free(out->x); out->x = NULL; return -1; }

    for (i = 0; i < w->nidx; i++) {
        WsTraceEnt *e = &w->idx[i];
        double     endt;
        long       j;
        if (!scnl_match(e->sta, sta) || !scnl_match(e->net, net) ||
            !scnl_match(e->chan, chan) || !scnl_match(e->loc, loc)) continue;
        endt = e->start + (e->nsamp > 1 ? (double)(e->nsamp - 1) / e->rate : 0.0);
        if (endt < t0 || e->start > t1) continue;
        if (wstore_pread_full(fd, buf, (size_t)e->nsamp * sizeof(int32_t), e->offset) != 0)
            break;
        if (out->n == 0) {
            out->t0 = e->start;
            scnl_copy(out->sta, sizeof(out->sta), e->sta);
            scnl_copy(out->net, sizeof(out->net), e->net);
            scnl_copy(out->chan, sizeof(out->chan), e->chan);
            scnl_copy(out->loc, sizeof(out->loc), e->loc);
        }
        for (j = 0; j < e->nsamp; j++) out->x[out->n++] = (double)buf[j];
    }
    free(buf);
    if (out->n <= 0) {
        free(out->x);
        out->x = NULL;
        return -1;
    }
    return 0;
}

/* ------------------------------ store ------------------------------ */

static int store_get(WaveSource *w, const char *sta, const char *net, const char *chan,
                     const char *loc, double t0, double t1, WaveTrace *out)
{
    WStoreTrace st;
    int         r;

    if (!w->store) return -1;
    memset(&st, 0, sizeof(st));
    r = wstore_get(w->store, sta, net, chan, loc, t0, t1, &st);
    if (r != 0) return -1;

    out->x = (double *)malloc((size_t)st.n * sizeof(double));
    if (!out->x) { wstore_trace_free(&st); return -1; }
    for (long i = 0; i < st.n; i++) out->x[i] = (double)st.samples[i];
    out->n = st.n;
    out->t0 = st.t0;
    out->samprate = st.samprate;
    out->dt = 1.0 / st.samprate;
    scnl_copy(out->sta, sizeof(out->sta), st.sta);
    scnl_copy(out->net, sizeof(out->net), st.net);
    scnl_copy(out->chan, sizeof(out->chan), st.chan);
    scnl_copy(out->loc, sizeof(out->loc), st.loc);
    wstore_trace_free(&st);
    return 0;
}

/* ------------------------------ API ------------------------------ */

int wave_open(WaveSource **out, const WaveSrcCfg *cfg)
{
    WaveSource *w;

    if (!out || !cfg) return -1;
    if (cfg->mode != WSRC_TRACES && cfg->mode != WSRC_STORE) return -1;

    w = (WaveSource *)calloc(1, sizeof(*w));
    if (!w) return -1;
    w->cfg = *cfg;
    if (cfg->store_root) scnl_copy(w->store_root, sizeof(w->store_root), cfg->store_root);
    if (cfg->traces_or_null) scnl_copy(w->trace_path, sizeof(w->trace_path), cfg->traces_or_null);

    if (cfg->mode == WSRC_TRACES) {
        if (!w->trace_path[0]) { free(w); return -1; }
        w->traces = fopen(w->trace_path, "rb");
        if (!w->traces) { free(w); return -1; }
        if (trace_index(w) != 0) {
            fclose(w->traces);
            free(w->idx);
            free(w);
            return -1;
        }
    } else if (cfg->mode == WSRC_STORE) {
        if (!w->store_root[0] || wstore_open(&w->store, w->store_root, NULL) != 0) {
            free(w);
            return -1;
        }
    }
    *out = w;
    return 0;
}

int wave_get(WaveSource *w, const char *sta, const char *net, const char *chan,
             const char *loc, double t0, double t1, WaveTrace *out)
{
    if (!w || !out) return -1;
    memset(out, 0, sizeof(*out));

    if (w->cfg.mode == WSRC_STORE) return store_get(w, sta, net, chan, loc, t0, t1, out);
    if (w->cfg.mode == WSRC_TRACES)  return trace_get(w, sta, net, chan, loc, t0, t1, out);
    return -1;
}

void wave_close(WaveSource *w)
{
    if (!w) return;
    if (w->traces) fclose(w->traces);
    if (w->store) wstore_close(w->store);
    free(w->idx);
    free(w);
}
