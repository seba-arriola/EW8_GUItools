#define _GNU_SOURCE
#include "wstore.h"
#include "wstore_internal.h"

#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

struct WStore {
    char       *root;
    WStoreOpts  opts;
};

int wstore_open(WStore **out, const char *root, const WStoreOpts *opts)
{
    WStore *s;
    if (!out || !root) return -1;
    s = (WStore *)calloc(1, sizeof(*s));
    if (!s) return -1;
    s->root = strdup(root);
    if (!s->root) { free(s); return -1; }
    if (opts) {
        s->opts = *opts;
    } else {
        s->opts.retention_days = 0;
        s->opts.reorder_ms = 0;
        s->opts.normalize_i4 = 1;
    }
    *out = s;
    return 0;
}

void wstore_close(WStore *s)
{
    if (!s) return;
    free(s->root);
    free(s);
}

int wstore_segment_path(char *buf, size_t n, const char *root, const char *sta,
                        const char *net, const char *loc, const char *chan, double t_epoch)
{
    char dir[1200], day[16];
    int  r;
    if (!buf) return -1;
    if (wstore_scnl_dir(dir, sizeof(dir), root, sta, net, loc, chan) != 0) return -1;
    if (wstore_day_of(t_epoch, day, sizeof(day)) != 0) return -1;
    r = snprintf(buf, n, "%s/%s.ws", dir, day);
    return (r > 0 && (size_t)r < n) ? 0 : -1;
}

void wstore_trace_free(WStoreTrace *t)
{
    if (!t) return;
    free(t->samples);
    t->samples = NULL;
    t->n = 0;
}

#define WSTORE_MAX_GET_SAMPLES (50L * 1000L * 1000L)

typedef struct {
    char   path[1500];
    time_t day;
} WSegRef;

typedef struct {
    WStoreIdxEnt e;
    time_t       day;
    int          seg_idx;
} WMatch;

static int cmp_match(const void *a, const void *b)
{
    const WMatch *x = (const WMatch *)a, *y = (const WMatch *)b;
    if (x->e.start < y->e.start) return -1;
    if (x->e.start > y->e.start) return 1;
    if (x->day < y->day) return -1;
    if (x->day > y->day) return 1;
    if (x->e.offset < y->e.offset) return -1;
    if (x->e.offset > y->e.offset) return 1;
    return 0;
}

int wstore_get(WStore *s, const char *sta, const char *net, const char *chan,
               const char *loc, double t0, double t1, WStoreTrace *out)
{
    char           dir[1200];
    char           s_sta[8], s_net[10], s_loc[4], s_chan[8];
    DIR           *dp;
    struct dirent *de;
    WSegRef       *segs = NULL;
    int            nsegs = 0, capsegs = 0;
    WMatch        *m = NULL;
    long           nm = 0, cap = 0;
    double         rate, tt0, last_end, span;
    long           n;
    int32_t       *buf;
    int32_t        max_nsamp = 0;
    uint8_t       *recbuf = NULL;
    int            cur_seg = -1, cur_fd = -1;

    if (!s || !out || !isfinite(t0) || !isfinite(t1) || t1 < t0) return -1;
    if (wstore_norm_scnl_n(sta, 7, net, 9, loc, 3, chan, 7,
                           s_sta, s_net, s_loc, s_chan) != 0)
        return -1;
    if (wstore_scnl_dir(dir, sizeof(dir), s->root, s_sta, s_net, s_loc, s_chan) != 0)
        return -1;
    dp = opendir(dir);
    if (!dp) return 1;   /* sin datos */

    while ((de = readdir(dp)) != NULL) {
        char          segpath[1500], idxp[1500];
        time_t        seg_day;
        int           ifd, rs, ri, seg_id = -1;
        struct stat   ist;
        WStoreIdxHdr  h;
        int64_t       f = -1, l = -1, nent, i;
        WStoreIdxEnt *ents = NULL;

        if (wstore_parse_seg_name(de->d_name, &seg_day) != 0) continue;
        if (!wstore_seg_overlaps(de->d_name, t0, t1)) continue;

        rs = snprintf(segpath, sizeof(segpath), "%s/%s", dir, de->d_name);
        ri = snprintf(idxp, sizeof(idxp), "%s/%.8s.idx", dir, de->d_name);
        if (rs <= 0 || (size_t)rs >= sizeof(segpath) ||
            ri <= 0 || (size_t)ri >= sizeof(idxp))
            continue;

        ifd = open(idxp, O_RDONLY);
        if (ifd < 0) continue;
        if (fstat(ifd, &ist) != 0 ||
            wstore_index_hdr_read(ifd, &h) != 0 ||
            wstore_index_lookup(&h, ifd, t0, t1, &f, &l) <= 0 || f < 0 || l < f) {
            close(ifd);
            continue;
        }
        /* Acota `l` a las entradas fisicamente presentes en el .idx */
        {
            int64_t max_in_file = ((int64_t)ist.st_size - (int64_t)WSTORE_IDX_HDR_SIZE) /
                                  (int64_t)WSTORE_IDX_ENT_SIZE;
            if (l >= max_in_file) l = max_in_file - 1;
            if (l < f) { close(ifd); continue; }
        }

        nent = l - f + 1;
        ents = (WStoreIdxEnt *)malloc((size_t)nent * sizeof(*ents));
        if (!ents) {
            close(ifd);
            closedir(dp);
            free(m);
            free(segs);
            return -1;
        }
        if (wstore_pread_full(ifd, ents, (size_t)nent * sizeof(*ents),
                              (int64_t)WSTORE_IDX_HDR_SIZE +
                              f * (int64_t)WSTORE_IDX_ENT_SIZE) != 0) {
            free(ents);
            close(ifd);
            continue;
        }
        close(ifd);

        for (i = 0; i < nent; i++) {
            WStoreIdxEnt e = ents[i];
            if (!isfinite(e.start) || !isfinite(e.end) || !isfinite(e.rate)) continue;
            if (e.rate <= 0.0 || e.nsamp <= 0 || e.nsamp > WSTORE_MAX_NSAMP || e.offset < 0)
                continue;
            if (e.end < t0 || e.start > t1) continue;

            if (seg_id < 0) {
                if (nsegs == capsegs) {
                    int      nc = capsegs ? capsegs * 2 : 4;
                    WSegRef *ns = (WSegRef *)realloc(segs, (size_t)nc * sizeof(*ns));
                    if (!ns) { free(ents); free(m); free(segs); closedir(dp); return -1; }
                    segs = ns;
                    capsegs = nc;
                }
                seg_id = nsegs++;
                memcpy(segs[seg_id].path, segpath, sizeof(segs[seg_id].path));
                segs[seg_id].day = seg_day;
            }
            if (nm == cap) {
                WMatch *tmp;
                cap = cap ? cap * 2 : 64;
                tmp = (WMatch *)realloc(m, (size_t)cap * sizeof(*m));
                if (!tmp) { free(ents); free(m); free(segs); closedir(dp); return -1; }
                m = tmp;
            }
            m[nm].e       = e;
            m[nm].day     = seg_day;
            m[nm].seg_idx = seg_id;
            if (e.nsamp > max_nsamp) max_nsamp = e.nsamp;
            nm++;
        }
        free(ents);
    }
    closedir(dp);

    if (nm == 0) { free(m); free(segs); return 1; }

    qsort(m, (size_t)nm, sizeof(*m), cmp_match);

    rate     = m[0].e.rate;
    tt0      = m[0].e.start;
    last_end = m[0].e.end;
    for (long k = 1; k < nm; k++) {
        if (fabs(m[k].e.rate - rate) <= 1e-2 * rate && m[k].e.end > last_end)
            last_end = m[k].e.end;
    }
    if (rate <= 0.0) { free(m); free(segs); return -1; }

    span = (last_end - tt0) * rate;
    if (!isfinite(span) || span < 0.0 || span > (double)(WSTORE_MAX_GET_SAMPLES - 1)) {
        free(m);
        free(segs);
        return -1;
    }
    n = (long)llround(span) + 1;
    if (n <= 0) n = 1;

    buf = (int32_t *)calloc((size_t)n, sizeof(int32_t));
    if (!buf) { free(m); free(segs); return -1; }

    recbuf = (uint8_t *)malloc(sizeof(TRACE2_HEADER) + (size_t)max_nsamp * sizeof(int32_t));
    if (!recbuf) { free(buf); free(m); free(segs); return -1; }

    for (long k = 0; k < nm; k++) {
        TRACE2_HEADER  hh;
        const int32_t *sm;
        size_t         recsz;

        if (fabs(m[k].e.rate - rate) > 1e-2 * rate) continue;

        if (m[k].seg_idx != cur_seg) {
            if (cur_fd >= 0) close(cur_fd);
            cur_seg = m[k].seg_idx;
            cur_fd  = open(segs[cur_seg].path, O_RDONLY);
        }
        if (cur_fd < 0) continue;

        recsz = sizeof(TRACE2_HEADER) + (size_t)m[k].e.nsamp * sizeof(int32_t);
        if (wstore_pread_full(cur_fd, recbuf, recsz, m[k].e.offset) != 0) continue;
        memcpy(&hh, recbuf, sizeof(hh));
        if (!wstore_header_valid(&hh) || hh.nsamp != m[k].e.nsamp) continue;
        if (fabs(hh.samprate - rate) > 1e-2 * rate) continue;

        sm = (const int32_t *)(recbuf + sizeof(TRACE2_HEADER));
        if (fabs(hh.samprate - rate) <= 1e-4 * rate) {
            long idx0 = lround((hh.starttime - tt0) * rate);
            long j0 = 0, j1 = hh.nsamp;
            if (idx0 < 0) { j0 = -idx0; idx0 = 0; }
            if (j0 < j1 && idx0 < n) {
                if (idx0 + (j1 - j0) > n) j1 = j0 + (n - idx0);
                if (j1 > j0)
                    memcpy(&buf[idx0], &sm[j0], (size_t)(j1 - j0) * sizeof(int32_t));
            }
        } else {
            double dt_off = hh.starttime - tt0;
            for (int j = 0; j < hh.nsamp; j++) {
                long idx = lround((dt_off + (double)j / hh.samprate) * rate);
                if (idx >= 0 && idx < n) buf[idx] = sm[j];
            }
        }
    }
    if (cur_fd >= 0) close(cur_fd);
    free(recbuf);
    free(segs);
    free(m);

    memset(out, 0, sizeof(*out));
    snprintf(out->sta,  sizeof(out->sta),  "%s", s_sta);
    snprintf(out->net,  sizeof(out->net),  "%s", s_net);
    snprintf(out->chan, sizeof(out->chan), "%s", s_chan);
    snprintf(out->loc,  sizeof(out->loc),  "%s", s_loc);
    out->t0 = tt0;
    out->samprate = rate;
    out->n = n;
    out->samples = buf;
    return 0;
}

int wstore_scnls(WStore *s, char (*out)[WSTORE_SCNL_LEN], int cap)
{
    DIR           *dp;
    struct dirent *de;
    int            n = 0;

    if (!s) return -1;
    dp = opendir(s->root);
    if (!dp) return 0;
    while ((de = readdir(dp)) != NULL) {
        char        p[1600];
        struct stat st;
        int         rp;
        if (de->d_name[0] == '.') continue;
        rp = snprintf(p, sizeof(p), "%s/%s", s->root, de->d_name);
        if (rp <= 0 || (size_t)rp >= sizeof(p)) continue;
        if (stat(p, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (out && n < cap)
            (void)snprintf(out[n], WSTORE_SCNL_LEN, "%.*s",
                           WSTORE_SCNL_LEN - 1, de->d_name);
        n++;
    }
    closedir(dp);
    return n;
}

/* Borra (o, en dry-run, solo mide) un fichero de segmento. Solo cuenta lo que
 * se borro DE VERDAD: si el `unlink` falla, no suma ni bytes ni fichero. */
static void prune_one(const char *path, int dry, long *removed, long *bytes)
{
    struct stat sb;

    if (stat(path, &sb) != 0) return;          /* no existe: nada que contar */
    if (dry) { (*removed)++; *bytes += (long)sb.st_size; return; }
    if (unlink(path) == 0) { (*removed)++; *bytes += (long)sb.st_size; }
}

int wstore_prune_ex(WStore *s, long keep_days, unsigned flags, WStorePruneStats *st)
{
    WStorePruneStats c = { 0, 0, 0 };
    DIR           *dp;
    struct dirent *de;
    time_t         now, today, cutoff;
    struct tm      tm;
    int            dry = (flags & WSTORE_PRUNE_DRY_RUN) != 0;

    if (st) memset(st, 0, sizeof(*st));
    if (!s) return -1;
    if (keep_days <= 0) return 0;
    now = time(NULL);
    if (!gmtime_r(&now, &tm)) return -1;
    tm.tm_hour = 0; tm.tm_min = 0; tm.tm_sec = 0;
    today = timegm(&tm);
    cutoff = today - (time_t)keep_days * 86400;

    dp = opendir(s->root);
    if (!dp) return 0;
    while ((de = readdir(dp)) != NULL) {
        char           dir[1600];
        DIR           *sd;
        struct dirent *fe;
        int            rd;
        if (de->d_name[0] == '.') continue;
        rd = snprintf(dir, sizeof(dir), "%s/%s", s->root, de->d_name);
        if (rd <= 0 || (size_t)rd >= sizeof(dir)) continue;
        sd = opendir(dir);
        if (!sd) continue;
        while ((fe = readdir(sd)) != NULL) {
            time_t day;
            /* Nombre EXACTO `YYYYMMDD.ws` con una fecha UTC real. */
            if (wstore_parse_seg_name(fe->d_name, &day) != 0) continue;
            if (day < cutoff) {
                char p[1800], ip[1800];
                int  rp = snprintf(p, sizeof(p), "%s/%s", dir, fe->d_name);
                int  ri = snprintf(ip, sizeof(ip), "%s/%.8s.idx", dir, fe->d_name);
                if (rp > 0 && (size_t)rp < sizeof(p))
                    prune_one(p,  dry, &c.segments_removed, &c.bytes_freed);
                if (ri > 0 && (size_t)ri < sizeof(ip))
                    prune_one(ip, dry, &c.idx_removed,   &c.bytes_freed);
            }
        }
        closedir(sd);
    }
    closedir(dp);
    if (st) *st = c;
    return 0;
}

int wstore_prune(WStore *s, long keep_days)
{
    return wstore_prune_ex(s, keep_days, 0u, NULL);
}

int wstore_prune_stats(WStore *s, long keep_days, WStorePruneStats *st)
{
    return wstore_prune_ex(s, keep_days, 0u, st);
}
