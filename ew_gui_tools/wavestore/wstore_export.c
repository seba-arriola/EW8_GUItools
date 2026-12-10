#define _GNU_SOURCE
#include "wstore.h"
#include "wstore_internal.h"

#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char   path[1600];
    time_t day;
} ExpSeg;

typedef struct {
    WStoreIdxEnt e;
    time_t       day;
    int          seg_idx;
} ExpMatch;

static int cmp_exp(const void *a, const void *b)
{
    const ExpMatch *x = (const ExpMatch *)a, *y = (const ExpMatch *)b;
    if (x->e.start < y->e.start) return -1;
    if (x->e.start > y->e.start) return 1;
    if (x->day < y->day) return -1;
    if (x->day > y->day) return 1;
    if (x->e.offset < y->e.offset) return -1;
    if (x->e.offset > y->e.offset) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    const char    *root = NULL, *scnl = NULL, *out = NULL;
    double         t0 = -1, t1 = -1;
    char           net[16], sta[16], loc[8], chan[8], dir[1500];
    FILE          *o;
    DIR           *dp;
    struct dirent *de;
    ExpSeg        *segs = NULL;
    int            nsegs = 0, capsegs = 0;
    ExpMatch      *m = NULL;
    long           nm = 0, capm = 0, n = 0;
    int            cur_seg = -1, cur_fd = -1, io_err = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--scnl") && i + 1 < argc) scnl = argv[++i];
        else if (!strcmp(argv[i], "--start") && i + 1 < argc) t0 = atof(argv[++i]);
        else if (!strcmp(argv[i], "--end") && i + 1 < argc) t1 = atof(argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
    }
    if (!root || !scnl || !out || !isfinite(t0) || !isfinite(t1) ||
        t0 < 0 || t1 < 0 || t1 < t0) {
        fprintf(stderr, "Uso: wstore_export --root <store> --scnl NET.STA.LOC.CHAN "
                        "--start <epoch> --end <epoch> --out <file.traces>\n");
        return 1;
    }
    if (sscanf(scnl, "%15[^.].%15[^.].%7[^.].%7s", net, sta, loc, chan) != 4) {
        fprintf(stderr, "wstore_export: SCNL invalido <%s>\n", scnl);
        return 1;
    }
    if (wstore_scnl_dir(dir, sizeof(dir), root, sta, net, loc, chan) != 0) return 1;

    dp = opendir(dir);
    if (!dp) {
        fprintf(stderr, "wstore_export: sin datos en %s\n", dir);
        return 1;
    }

    while ((de = readdir(dp)) != NULL) {
        char         segpath[1600], idxp[1600];
        time_t       seg_day;
        int          ifd, rs, ri, seg_id = -1;
        WStoreIdxHdr h;
        int64_t      f = -1, l = -1, i;

        if (wstore_parse_seg_name(de->d_name, &seg_day) != 0) continue;
        if (!wstore_seg_overlaps(de->d_name, t0, t1)) continue;
        rs = snprintf(segpath, sizeof(segpath), "%s/%s", dir, de->d_name);
        ri = snprintf(idxp, sizeof(idxp), "%s/%.8s.idx", dir, de->d_name);
        if (rs <= 0 || (size_t)rs >= sizeof(segpath) ||
            ri <= 0 || (size_t)ri >= sizeof(idxp))
            continue;

        ifd = open(idxp, O_RDONLY);
        if (ifd < 0) continue;
        if (wstore_index_hdr_read(ifd, &h) == 0 &&
            wstore_index_lookup(&h, ifd, t0, t1, &f, &l) > 0) {
            for (i = f; i <= l; i++) {
                WStoreIdxEnt e;
                if (wstore_index_ent_read(ifd, i, &e) != 0) continue;
                if (e.end < t0 || e.start > t1) continue;
                if (seg_id < 0) {
                    if (nsegs == capsegs) {
                        int     nc = capsegs ? capsegs * 2 : 4;
                        ExpSeg *ns = (ExpSeg *)realloc(segs, (size_t)nc * sizeof(*ns));
                        if (!ns) { close(ifd); closedir(dp); free(m); free(segs); return 1; }
                        segs = ns;
                        capsegs = nc;
                    }
                    seg_id = nsegs++;
                    memcpy(segs[seg_id].path, segpath, sizeof(segs[seg_id].path));
                    segs[seg_id].day = seg_day;
                }
                if (nm == capm) {
                    long      nc = capm ? capm * 2 : 64;
                    ExpMatch *nm_arr = (ExpMatch *)realloc(m, (size_t)nc * sizeof(*nm_arr));
                    if (!nm_arr) { close(ifd); closedir(dp); free(m); free(segs); return 1; }
                    m = nm_arr;
                    capm = nc;
                }
                m[nm].e       = e;
                m[nm].day     = seg_day;
                m[nm].seg_idx = seg_id;
                nm++;
            }
        }
        close(ifd);
    }
    closedir(dp);

    if (nm > 1) qsort(m, (size_t)nm, sizeof(*m), cmp_exp);

    o = fopen(out, "wb");
    if (!o) { perror(out); free(m); free(segs); return 1; }

    for (long k = 0; k < nm; k++) {
        TRACE2_HEADER hh;
        int32_t      *s = NULL;

        if (m[k].seg_idx != cur_seg) {
            if (cur_fd >= 0) close(cur_fd);
            cur_seg = m[k].seg_idx;
            cur_fd  = open(segs[cur_seg].path, O_RDONLY);
        }
        if (cur_fd < 0) continue;
        if (wstore_read_record(cur_fd, m[k].e.offset, &hh, &s) != 0) continue;
        if (fwrite(&hh, sizeof(hh), 1, o) != 1 ||
            fwrite(s, sizeof(int32_t), (size_t)hh.nsamp, o) != (size_t)hh.nsamp) {
            free(s);
            io_err = 1;
            break;
        }
        free(s);
        n++;
    }
    if (cur_fd >= 0) close(cur_fd);
    if (fflush(o) != 0) io_err = 1;
    if (fclose(o) != 0) io_err = 1;
    free(m);
    free(segs);

    if (io_err) {
        fprintf(stderr, "wstore_export: error de escritura en %s\n", out);
        unlink(out);
        return 1;
    }
    fprintf(stderr, "wstore_export: %ld registros -> %s\n", n, out);
    return n > 0 ? 0 : 1;
}
