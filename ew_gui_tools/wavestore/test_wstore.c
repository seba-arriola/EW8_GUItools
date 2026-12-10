#define _GNU_SOURCE
#include "wstore.h"
#include "wstore_writer.h"
#include "wstore_internal.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void rm_tree(const char *path)
{
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            char p[1400];
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
            rm_tree(p);
        }
        closedir(d);
    }
    remove(path);
}

static void mkrec(TRACE2_HEADER *h, const char *sta, const char *net, const char *loc,
                  const char *chan, double t0, double rate, int nsamp)
{
    memset(h, 0, sizeof(*h));
    snprintf(h->sta, sizeof(h->sta), "%s", sta);
    snprintf(h->net, sizeof(h->net), "%s", net);
    snprintf(h->chan, sizeof(h->chan), "%s", chan);
    snprintf(h->loc, sizeof(h->loc), "%s", loc);
    h->starttime = t0;
    h->samprate = rate;
    h->nsamp = nsamp;
    h->endtime = t0 + (nsamp > 1 ? (nsamp - 1) / rate : 0.0);
    memcpy(h->datatype, "i4", 3);
    h->version[0] = '2';
    h->version[1] = '0';
}

int main(void)
{
    char         root[] = "/tmp/wstore_test_XXXXXX";
    WStoreOpts   o;
    WStoreWriter *w = NULL;
    WStore       *s = NULL;
    WStoreTrace  tr;
    TRACE2_HEADER h;
    double        t0 = 1700000000.0, rate = 100.0, t2, t3;
    int           n1 = 100, n2 = 50, n3 = 200;
    int32_t      *s1, *s2, *s3;
    int           ok;

    if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }

    memset(&o, 0, sizeof(o));
    o.normalize_i4 = 1;

    s1 = (int32_t *)malloc((size_t)n1 * 4);
    s2 = (int32_t *)malloc((size_t)n2 * 4);
    s3 = (int32_t *)malloc((size_t)n3 * 4);
    for (int i = 0; i < n1; i++) s1[i] = i + 1;
    for (int i = 0; i < n2; i++) s2[i] = 1000 + i;
    for (int i = 0; i < n3; i++) s3[i] = 5000 + i;

    CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "HHZ") == 0);
    mkrec(&h, "ABC", "CX", "--", "HHZ", t0, rate, n1);
    CHECK(wstore_writer_append(w, &h, s1) == 0);
    t2 = t0 + n1 / rate;
    mkrec(&h, "ABC", "CX", "--", "HHZ", t2, rate, n2);
    CHECK(wstore_writer_append(w, &h, s2) == 0);
    t3 = t2 + n2 / rate;
    mkrec(&h, "ABC", "CX", "--", "HHZ", t3, rate, n3);
    CHECK(wstore_writer_append(w, &h, s3) == 0);
    CHECK(wstore_writer_flush(w) == 0);
    wstore_writer_close(w);

    /* --- lectura por ventana (AC2: indice == escaneo secuencial) --------- */
    CHECK(wstore_open(&s, root, &o) == 0);
    memset(&tr, 0, sizeof(tr));
    CHECK(wstore_get(s, "ABC", "CX", "HHZ", "--", t0, t3 + n3 / rate, &tr) == 0);
    CHECK(tr.n == n1 + n2 + n3);
    CHECK(fabs(tr.t0 - t0) < 1e-6);
    CHECK(fabs(tr.samprate - rate) < 1e-9);
    ok = 1;
    for (int i = 0; i < n1; i++) if (tr.samples[i] != s1[i]) ok = 0;
    for (int i = 0; i < n2; i++) if (tr.samples[n1 + i] != s2[i]) ok = 0;
    for (int i = 0; i < n3; i++) if (tr.samples[n1 + n2 + i] != s3[i]) ok = 0;
    CHECK(ok);
    wstore_trace_free(&tr);

    /* --- ventana sin datos / SCNL inexistente ---------------------------- */
    memset(&tr, 0, sizeof(tr));
    CHECK(wstore_get(s, "ABC", "CX", "HHZ", "--", t0 + 100000, t0 + 100010, &tr) == 1);
    CHECK(wstore_get(s, "ZZZ", "CX", "HHZ", "--", t0, t0 + 10, &tr) == 1);
    wstore_close(s);

    /* --- recuperacion del indice (borrado) ------------------------------- */
    {
        char segpath[1500], idxp[1500], *dot;
        CHECK(wstore_segment_path(segpath, sizeof(segpath), root, "ABC", "CX", "--", "HHZ", t0) == 0);
        snprintf(idxp, sizeof(idxp), "%s", segpath);
        dot = strrchr(idxp, '.');
        if (dot) strcpy(dot, ".idx");
        unlink(idxp);

        CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "HHZ") == 0);
        mkrec(&h, "ABC", "CX", "--", "HHZ", t3 + n3 / rate, rate, 10);
        {
            int32_t extra[10];
            for (int i = 0; i < 10; i++) extra[i] = 9000 + i;
            CHECK(wstore_writer_append(w, &h, extra) == 0);
        }
        wstore_writer_close(w);

        CHECK(wstore_open(&s, root, &o) == 0);
        memset(&tr, 0, sizeof(tr));
        CHECK(wstore_get(s, "ABC", "CX", "HHZ", "--", t0, t3 + n3 / rate + 0.1, &tr) == 0);
        CHECK(tr.n == n1 + n2 + n3 + 10);
        CHECK(tr.samples[tr.n - 1] == 9009);
        wstore_trace_free(&tr);
        wstore_close(s);
    }

    /* --- rollover de dia (I4) -------------------------------------------- */
    {
        double tmid = 1700000000.0;   /* 2023-11-14T22:13:20Z */
        double dayend = 1700006400.0; /* 2023-11-15T00:00:00Z */
        CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "HHN") == 0);
        mkrec(&h, "ABC", "CX", "--", "HHN", dayend - 1.0, rate, 100);
        CHECK(wstore_writer_append(w, &h, s1) == 0);
        mkrec(&h, "ABC", "CX", "--", "HHN", dayend, rate, 100);
        CHECK(wstore_writer_append(w, &h, s2) == 0);
        wstore_writer_close(w);
        CHECK(wstore_open(&s, root, &o) == 0);
        memset(&tr, 0, sizeof(tr));
        CHECK(wstore_get(s, "ABC", "CX", "HHN", "--", dayend - 2.0, dayend + 2.0, &tr) == 0);
        CHECK(tr.n == 200);
        CHECK(tr.samples[0] == s1[0]);
        CHECK(tr.samples[100] == s2[0]);
        wstore_trace_free(&tr);
        wstore_close(s);
        (void)tmid;
    }

    /* --- H1: wstore_seg_overlaps rechaza .idx / fechas falsas y nsamp=51 -- */
    {
        int32_t p51[51];
        CHECK(wstore_seg_overlaps("20231114.ws",  t0, t0 + 10.0) == 1);
        CHECK(wstore_seg_overlaps("20231114.idx", t0, t0 + 10.0) == 0);
        CHECK(wstore_seg_overlaps("20231114.ws.bak", t0, t0 + 10.0) == 0);
        CHECK(wstore_seg_overlaps("20230231.ws",  1677628800.0, 1678000000.0) == 0);

        for (int i = 0; i < 51; i++) p51[i] = 700 + i;
        CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "HHE") == 0);
        for (int k = 0; k < 40; k++) {
            mkrec(&h, "ABC", "CX", "--", "HHE", t0 + (double)k * 51.0 / rate, rate, 51);
            CHECK(wstore_writer_append(w, &h, p51) == 0);
        }
        wstore_writer_close(w);

        CHECK(wstore_open(&s, root, &o) == 0);
        memset(&tr, 0, sizeof(tr));
        CHECK(wstore_get(s, "ABC", "CX", "HHE", "--", t0, t0 + 30.0, &tr) == 0);
        CHECK(tr.n == 40 * 51);
        ok = 1;
        for (int k = 0; k < 40; k++)
            for (int i = 0; i < 51; i++)
                if (tr.samples[k * 51 + i] != 700 + i) ok = 0;
        CHECK(ok);
        wstore_trace_free(&tr);
        wstore_close(s);
    }

    /* --- H2/H3: endianness s4/s2 y proteccion contra paquetes truncados -- */
    {
        TRACE2_HEADER hb;
        uint32_t      raw_s4[4];
        uint16_t      raw_s2[4];
        int32_t      *out_s = NULL;
        int32_t       exp4[4] = { 1, -2, 300000, -400000 };
        int16_t       exp2[4] = { 12, -345, 32000, -32000 };

        mkrec(&hb, "ABC", "CX", "--", "HHZ", t0, rate, 4);
        memcpy(hb.datatype, "s4", 3);
        wstore_swap_header(&hb);   /* simula paquete SPARC big-endian del ring */
        for (int i = 0; i < 4; i++) raw_s4[i] = __builtin_bswap32((uint32_t)exp4[i]);

        /* Truncado (15 bytes < 4*4): debe fallar sin leer fuera */
        {
            TRACE2_HEADER htrunc = hb;
            CHECK(wstore_normalize_packet(&htrunc, raw_s4, 15, &out_s) < 0);
            CHECK(out_s == NULL);
        }
        CHECK(wstore_normalize_packet(&hb, raw_s4, sizeof(raw_s4), &out_s) == 0);
        CHECK(hb.nsamp == 4 && memcmp(hb.datatype, "i4", 2) == 0);
        for (int i = 0; i < 4; i++) CHECK(out_s[i] == exp4[i]);
        free(out_s);
        out_s = NULL;

        mkrec(&hb, "ABC", "CX", "--", "HHZ", t0, rate, 4);
        memcpy(hb.datatype, "s2", 3);
        wstore_swap_header(&hb);
        for (int i = 0; i < 4; i++) {
            uint16_t u = (uint16_t)exp2[i];
            raw_s2[i] = (uint16_t)((u >> 8) | (u << 8));
        }
        CHECK(wstore_normalize_packet(&hb, raw_s2, sizeof(raw_s2), &out_s) == 0);
        for (int i = 0; i < 4; i++) CHECK(out_s[i] == (int32_t)exp2[i]);
        free(out_s);
    }

    /* --- H6: rechazo de NaN / samprate<=0 y endtime con nsamp == 1 ------- */
    {
        int32_t one = 42;
        CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "BHZ") == 0);
        mkrec(&h, "ABC", "CX", "--", "BHZ", NAN, rate, 10);
        CHECK(wstore_writer_append(w, &h, s1) < 0);
        mkrec(&h, "ABC", "CX", "--", "BHZ", t0, 0.0, 10);
        CHECK(wstore_writer_append(w, &h, s1) < 0);
        mkrec(&h, "ABC", "CX", "--", "BHZ", t0, -50.0, 10);
        CHECK(wstore_writer_append(w, &h, s1) < 0);

        mkrec(&h, "ABC", "CX", "--", "BHZ", t0, rate, 1);
        h.endtime = NAN;   /* debe recalcularse a starttime */
        CHECK(wstore_writer_append(w, &h, &one) == 0);
        wstore_writer_close(w);

        CHECK(wstore_open(&s, root, &o) == 0);
        memset(&tr, 0, sizeof(tr));
        CHECK(wstore_get(s, "ABC", "CX", "BHZ", "--", t0 - 1.0, t0 + 1.0, &tr) == 0);
        CHECK(tr.n == 1 && tr.samples[0] == 42);
        wstore_trace_free(&tr);
        wstore_close(s);
    }

    /* --- H5: recuperacion tras crash con cola truncada y h.count > 0 ------ */
    {
        char         segpath[1500];
        FILE        *fp;
        struct stat  sb;
        int32_t      p10[10];
        TRACE2_HEADER hr;
        int          seq_count = 0;

        for (int i = 0; i < 10; i++) p10[i] = 100 + i;
        CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "LHZ") == 0);
        for (int k = 0; k < 3; k++) {
            mkrec(&h, "ABC", "CX", "--", "LHZ", t0 + (double)k * 10.0 / rate, rate, 10);
            CHECK(wstore_writer_append(w, &h, p10) == 0);
        }
        /* Prueba tambien suspend + reanudacion transparente */
        wstore_writer_suspend(w);
        mkrec(&h, "ABC", "CX", "--", "LHZ", t0 + 30.0 / rate, rate, 10);
        CHECK(wstore_writer_append(w, &h, p10) == 0);
        wstore_writer_close(w);

        /* Anexa 73 bytes truncados al final del .ws (simula SIGKILL en fwrite) */
        CHECK(wstore_segment_path(segpath, sizeof(segpath), root, "ABC", "CX", "--", "LHZ", t0) == 0);
        fp = fopen(segpath, "ab");
        CHECK(fp != NULL);
        if (fp) {
            char junk[73];
            memset(junk, 0x55, sizeof(junk));
            CHECK(fwrite(junk, 1, sizeof(junk), fp) == sizeof(junk));
            fclose(fp);
        }

        /* Reabrir debe detectar seg_size != expected, truncar los 73 bytes y anexar limpio */
        CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "LHZ") == 0);
        mkrec(&h, "ABC", "CX", "--", "LHZ", t0 + 40.0 / rate, rate, 10);
        CHECK(wstore_writer_append(w, &h, p10) == 0);
        wstore_writer_close(w);

        CHECK(stat(segpath, &sb) == 0);
        CHECK(sb.st_size == 5 * wstore_record_size(10));

        /* El .ws debe seguir siendo 100% legible secuencialmente sin .idx */
        fp = fopen(segpath, "rb");
        CHECK(fp != NULL);
        if (fp) {
            int32_t tmp[10];
            while (fread(&hr, sizeof(hr), 1, fp) == 1) {
                CHECK(hr.nsamp == 10);
                CHECK(fread(tmp, sizeof(int32_t), 10, fp) == 10);
                seq_count++;
            }
            fclose(fp);
        }
        CHECK(seq_count == 5);
    }

    /* --- H8: solapes con igual starttime ("el ultimo escrito gana") y rangos invalidos */
    {
        int32_t a10[10], b10[10];
        for (int i = 0; i < 10; i++) { a10[i] = 111; b10[i] = 999; }
        CHECK(wstore_writer_open(&w, root, "ABC", "CX", "--", "HNZ") == 0);
        mkrec(&h, "ABC", "CX", "--", "HNZ", t0, rate, 10);
        CHECK(wstore_writer_append(w, &h, a10) == 0);
        /* Retransmision SeedLink con el MISMO starttime: debe ganar b10 (999) */
        CHECK(wstore_writer_append(w, &h, b10) == 0);
        wstore_writer_close(w);

        CHECK(wstore_open(&s, root, &o) == 0);
        memset(&tr, 0, sizeof(tr));
        CHECK(wstore_get(s, "ABC", "CX", "HNZ", "--", t0 + 10.0, t0, &tr) < 0);
        CHECK(wstore_get(s, "ABC", "CX", "HNZ", "--", NAN, t0 + 1.0, &tr) < 0);
        CHECK(wstore_get(s, "ABC", "CX", "HNZ", "--", t0, t0 + 1.0, &tr) == 0);
        CHECK(tr.n == 10 && tr.samples[0] == 999 && tr.samples[9] == 999);
        wstore_trace_free(&tr);
        wstore_close(s);
    }

    free(s1); free(s2); free(s3);
    rm_tree(root);

    if (failures) { printf("%d FALLOS\n", failures); return 1; }
    printf("test_wstore OK\n");
    return 0;
}
