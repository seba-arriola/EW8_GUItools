#define _GNU_SOURCE
#include "wstore_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

int wstore_index_hdr_read(int fd, WStoreIdxHdr *h)
{
    if (!h) return -1;
    if (wstore_pread_full(fd, h, sizeof(*h), 0) != 0) return -1;
    if (memcmp(h->magic, WSTORE_IDX_MAGIC, 8) != 0) return -1;
    if (h->version != WSTORE_IDX_VERSION) return -1;
    if (h->rec_size != WSTORE_IDX_ENT_SIZE) return -1;
    if (h->count < 0) return -1;
    return 0;
}

int wstore_index_hdr_write(int fd, const WStoreIdxHdr *h)
{
    if (!h) return -1;
    return wstore_pwrite_full(fd, h, sizeof(*h), 0);
}

int wstore_index_ent_read(int fd, int64_t i, WStoreIdxEnt *e)
{
    int64_t off;
    if (!e || i < 0) return -1;
    off = (int64_t)WSTORE_IDX_HDR_SIZE + i * (int64_t)WSTORE_IDX_ENT_SIZE;
    return wstore_pread_full(fd, e, sizeof(*e), off);
}

int wstore_index_ent_write(int fd, int64_t i, const WStoreIdxEnt *e)
{
    int64_t off;
    if (!e || i < 0) return -1;
    off = (int64_t)WSTORE_IDX_HDR_SIZE + i * (int64_t)WSTORE_IDX_ENT_SIZE;
    return wstore_pwrite_full(fd, e, sizeof(*e), off);
}

int wstore_index_lookup(const WStoreIdxHdr *h, int fd, double t0, double t1,
                        int64_t *first, int64_t *last)
{
    int64_t lo, hi, f = -1, l = -1;

    if (!h || !first || !last) return -1;
    if (h->count <= 0) return 0;

    /* Indice no ordenado (hubo desorden): rango completo, el llamador filtra. */
    if (!(h->flags & WSTORE_IDX_FLAG_SORTED)) {
        *first = 0;
        *last = h->count - 1;
        return 1;
    }

    /* Primera entrada cuyo `end` alcanza t0. */
    lo = 0; hi = h->count - 1;
    while (lo <= hi) {
        int64_t m = lo + (hi - lo) / 2;
        WStoreIdxEnt e;
        if (wstore_index_ent_read(fd, m, &e) != 0) return -1;
        if (e.end >= t0) { f = m; hi = m - 1; }
        else lo = m + 1;
    }
    if (f < 0) return 0;

    /* Ultima entrada cuyo `start` no supera t1. */
    lo = f; hi = h->count - 1;
    while (lo <= hi) {
        int64_t m = lo + (hi - lo) / 2;
        WStoreIdxEnt e;
        if (wstore_index_ent_read(fd, m, &e) != 0) return -1;
        if (e.start <= t1) { l = m; lo = m + 1; }
        else hi = m - 1;
    }
    if (l < f) return 0;

    *first = f;
    *last = l;
    return 1;
}

int wstore_index_rebuild(const char *seg_path, const char *idx_path)
{
    char         tmppath[1800];
    FILE        *tf;
    int          fd, r;
    struct stat  st;
    WStoreIdxHdr h;
    int64_t      off = 0;
    double       last_start = -1.0e300;
    int          have_prev = 0;

    if (!seg_path || !idx_path) return -1;
    r = snprintf(tmppath, sizeof(tmppath), "%s.tmp.%d", idx_path, (int)getpid());
    if (r <= 0 || (size_t)r >= sizeof(tmppath)) return -1;

    tf = fopen(seg_path, "rb");
    if (!tf) return -1;
    if (stat(seg_path, &st) != 0) { fclose(tf); return -1; }

    fd = open(tmppath, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { fclose(tf); return -1; }

    memset(&h, 0, sizeof(h));
    memcpy(h.magic, WSTORE_IDX_MAGIC, 8);
    h.version  = WSTORE_IDX_VERSION;
    h.rec_size = WSTORE_IDX_ENT_SIZE;
    h.count    = 0;
    h.flags    = WSTORE_IDX_FLAG_SORTED;
    if (wstore_index_hdr_write(fd, &h) != 0) {
        close(fd);
        unlink(tmppath);
        fclose(tf);
        return -1;
    }

    for (;;) {
        TRACE2_HEADER head;
        WStoreIdxEnt  e;
        long          recsz;

        if (fread(&head, sizeof(head), 1, tf) != 1) break;
        if (!wstore_header_valid(&head)) break;
        recsz = wstore_record_size(head.nsamp);
        /* Registro truncado al final (crash a medias): no lo indexamos. */
        if (off + recsz > (int64_t)st.st_size) break;

        e.start    = head.starttime;
        e.end      = head.starttime + (head.nsamp > 1 ? (double)(head.nsamp - 1) / head.samprate : 0.0);
        e.rate     = head.samprate;
        e.offset   = off;
        e.nsamp    = head.nsamp;
        e.reserved = 0;
        if (have_prev && e.start < last_start) h.flags &= ~WSTORE_IDX_FLAG_SORTED;
        last_start = e.start;
        have_prev  = 1;

        if (wstore_index_ent_write(fd, h.count, &e) != 0) {
            close(fd);
            unlink(tmppath);
            fclose(tf);
            return -1;
        }
        h.count++;
        off += recsz;

        if (fseeko(tf, (off_t)4 * head.nsamp, SEEK_CUR) != 0) break;
    }
    fclose(tf);

    if (wstore_index_hdr_write(fd, &h) != 0) {
        close(fd);
        unlink(tmppath);
        return -1;
    }
    (void)fdatasync(fd);
    close(fd);

    /* Restaura validez secuencial del .ws si quedo una cola parcial tras un crash. */
    if (off < (int64_t)st.st_size) {
        if (truncate(seg_path, (off_t)off) != 0) {
            unlink(tmppath);
            return -1;
        }
    }

    if (rename(tmppath, idx_path) != 0) {
        unlink(tmppath);
        return -1;
    }
    return 0;
}
