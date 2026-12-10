#define _GNU_SOURCE
#include "wstore_writer.h"
#include "wstore_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

struct WStoreWriter {
    char    root[1024];
    char    dir[1300];
    char    cur_day[16];
    FILE   *seg;
    int     idx_fd;
    int64_t count;
    int64_t seg_size;
    int64_t flags;
    double  last_start;
};

static int write_hdr_vals(int idx_fd, int64_t count, int64_t flags)
{
    WStoreIdxHdr h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, WSTORE_IDX_MAGIC, 8);
    h.version  = WSTORE_IDX_VERSION;
    h.rec_size = WSTORE_IDX_ENT_SIZE;
    h.count    = count;
    h.flags    = flags;
    return wstore_index_hdr_write(idx_fd, &h);
}

static int open_segment(WStoreWriter *w, const char *day)
{
    char         segpath[1600], idxp[1600];
    WStoreIdxHdr h;
    struct stat  ist;
    off_t        pos;
    int          need_rebuild = 0, r1, r2;

    r1 = snprintf(segpath, sizeof(segpath), "%s/%s.ws", w->dir, day);
    r2 = snprintf(idxp, sizeof(idxp), "%s/%s.idx", w->dir, day);
    if (r1 <= 0 || (size_t)r1 >= sizeof(segpath) ||
        r2 <= 0 || (size_t)r2 >= sizeof(idxp))
        return -1;

    w->seg = fopen(segpath, "r+b");
    if (!w->seg) w->seg = fopen(segpath, "w+b");
    if (!w->seg) return -1;
    if (fseeko(w->seg, 0, SEEK_END) != 0 || (pos = ftello(w->seg)) < 0) {
        fclose(w->seg);
        w->seg = NULL;
        return -1;
    }
    w->seg_size = (int64_t)pos;

    w->idx_fd = open(idxp, O_RDWR | O_CREAT, 0644);
    if (w->idx_fd < 0) { fclose(w->seg); w->seg = NULL; return -1; }
    if (fstat(w->idx_fd, &ist) != 0) {
        close(w->idx_fd); w->idx_fd = -1;
        fclose(w->seg); w->seg = NULL;
        return -1;
    }

    /* Camino rapido: segmento diario nuevo (0 bytes en .ws y .idx). */
    if (w->seg_size == 0 && ist.st_size == 0) {
        w->count      = 0;
        w->flags      = WSTORE_IDX_FLAG_SORTED;
        w->last_start = -1.0e300;
        if (write_hdr_vals(w->idx_fd, 0, WSTORE_IDX_FLAG_SORTED) != 0) {
            close(w->idx_fd); w->idx_fd = -1;
            fclose(w->seg); w->seg = NULL;
            return -1;
        }
        snprintf(w->cur_day, sizeof(w->cur_day), "%s", day);
        return 0;
    }

    if (wstore_index_hdr_read(w->idx_fd, &h) != 0) {
        need_rebuild = 1;
    } else if ((int64_t)ist.st_size != (int64_t)WSTORE_IDX_HDR_SIZE +
                                       h.count * (int64_t)WSTORE_IDX_ENT_SIZE) {
        need_rebuild = 1;
    } else if (h.count == 0) {
        if (w->seg_size != 0) need_rebuild = 1;
        else { w->count = 0; w->flags = h.flags; w->last_start = -1.0e300; }
    } else {
        WStoreIdxEnt elast;
        if (wstore_index_ent_read(w->idx_fd, h.count - 1, &elast) != 0 ||
            elast.nsamp <= 0 || elast.nsamp > WSTORE_MAX_NSAMP || elast.offset < 0 ||
            elast.offset + wstore_record_size(elast.nsamp) != w->seg_size) {
            need_rebuild = 1;   /* cola huerfana o registro truncado en .ws */
        } else {
            w->count      = h.count;
            w->flags      = h.flags;
            w->last_start = elast.start;
        }
    }

    if (need_rebuild) {
        close(w->idx_fd);
        w->idx_fd = -1;
        fclose(w->seg);
        w->seg = NULL;

        if (wstore_index_rebuild(segpath, idxp) != 0) return -1;

        w->seg = fopen(segpath, "r+b");
        if (!w->seg) return -1;
        if (fseeko(w->seg, 0, SEEK_END) != 0 || (pos = ftello(w->seg)) < 0) {
            fclose(w->seg); w->seg = NULL;
            return -1;
        }
        w->seg_size = (int64_t)pos;

        w->idx_fd = open(idxp, O_RDWR);
        if (w->idx_fd < 0 || wstore_index_hdr_read(w->idx_fd, &h) != 0) {
            if (w->idx_fd >= 0) close(w->idx_fd);
            fclose(w->seg);
            w->seg = NULL;
            w->idx_fd = -1;
            return -1;
        }
        w->count = h.count;
        w->flags = h.flags;
        if (w->count > 0) {
            WStoreIdxEnt e;
            if (wstore_index_ent_read(w->idx_fd, w->count - 1, &e) == 0) w->last_start = e.start;
            else w->last_start = -1.0e300;
        } else {
            w->last_start = -1.0e300;
        }
    }

    snprintf(w->cur_day, sizeof(w->cur_day), "%s", day);
    return 0;
}

int wstore_writer_open(WStoreWriter **out, const char *root, const char *sta,
                       const char *net, const char *loc, const char *chan)
{
    WStoreWriter *w;
    if (!out || !root || !sta || !net || !chan) return -1;
    w = (WStoreWriter *)calloc(1, sizeof(*w));
    if (!w) return -1;
    snprintf(w->root, sizeof(w->root), "%s", root);
    if (wstore_scnl_dir(w->dir, sizeof(w->dir), root, sta, net, loc, chan) != 0) {
        free(w);
        return -1;
    }
    if (wstore_mkdir_p(w->dir) != 0) { free(w); return -1; }
    w->idx_fd = -1;
    w->cur_day[0] = '\0';
    w->last_start = -1.0e300;
    *out = w;
    return 0;
}

int wstore_writer_append(WStoreWriter *w, const TRACE2_HEADER *h, const int32_t *samples)
{
    char          day[16];
    TRACE2_HEADER hh;
    WStoreIdxEnt  e;
    int64_t       off, nsz;

    if (!w || !h || !samples) return -1;
    if (!wstore_header_valid(h)) return -1;
    if (wstore_day_of(h->starttime, day, sizeof(day)) != 0) return -1;

    if (w->seg == NULL || strcmp(day, w->cur_day) != 0) {
        if (w->seg) { wstore_writer_flush(w); fclose(w->seg); w->seg = NULL; }
        if (w->idx_fd >= 0) { close(w->idx_fd); w->idx_fd = -1; }
        if (open_segment(w, day) != 0) return -1;
    }

    hh = *h;
    memcpy(hh.datatype, "i4", 3);
    if (!TRACE2_HEADER_VERSION_IS_21(&hh)) {
        hh.version[0] = TRACE2_VERSION0;
        hh.version[1] = TRACE2_VERSION1;
    }
    hh.endtime = hh.starttime + (hh.nsamp > 1 ? (double)(hh.nsamp - 1) / hh.samprate : 0.0);

    off = w->seg_size;
    if (wstore_append_record(w->seg, off, &hh, samples, &nsz) != 0 ||
        fflush(w->seg) != 0) {
        clearerr(w->seg);
        (void)fflush(w->seg);
        if (ftruncate(fileno(w->seg), (off_t)off) != 0) { /* rollback best-effort */ }
        return -1;
    }

    e.start    = hh.starttime;
    e.end      = hh.endtime;
    e.rate     = hh.samprate;
    e.offset   = off;
    e.nsamp    = hh.nsamp;
    e.reserved = 0;

    {
        int64_t new_flags = w->flags;
        if (w->count > 0 && e.start < w->last_start)
            new_flags &= ~WSTORE_IDX_FLAG_SORTED;

        if (wstore_index_ent_write(w->idx_fd, w->count, &e) != 0 ||
            write_hdr_vals(w->idx_fd, w->count + 1, new_flags) != 0) {
            if (ftruncate(fileno(w->seg), (off_t)off) != 0) { /* rollback best-effort */ }
            return -1;
        }
        w->seg_size   = nsz;
        w->flags      = new_flags;
        w->last_start = e.start;
        w->count++;
    }
    return 0;
}

int wstore_writer_flush(WStoreWriter *w)
{
    if (!w) return -1;
    if (!w->seg) return 0;
    if (fflush(w->seg) != 0) return -1;
    (void)fdatasync(fileno(w->seg));
    if (w->idx_fd >= 0) (void)fdatasync(w->idx_fd);
    return 0;
}

void wstore_writer_suspend(WStoreWriter *w)
{
    if (!w) return;
    if (w->seg) {
        (void)fflush(w->seg);
        fclose(w->seg);
        w->seg = NULL;
    }
    if (w->idx_fd >= 0) {
        close(w->idx_fd);
        w->idx_fd = -1;
    }
}

void wstore_writer_close(WStoreWriter *w)
{
    if (!w) return;
    if (w->seg) { wstore_writer_flush(w); fclose(w->seg); }
    if (w->idx_fd >= 0) close(w->idx_fd);
    free(w);
}
