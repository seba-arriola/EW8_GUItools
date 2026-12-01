#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libmseed2.h>
#include <trace_buf.h>
#include <ewgui/sds.h>
#include <wstore.h>

#define MAX_STA   1024
#define SDS_DAY   86400.0

typedef struct {
    int  pin;
    char sta[8];
    char chan[8];
    char net[10];
    char loc[4];
} StaEntry;

static int load_sta(const char *path, StaEntry *out, int cap)
{
    FILE *fp = fopen(path, "r");
    char line[512];
    int n = 0;

    if (!fp) { perror(path); return -1; }
    while (fgets(line, sizeof(line), fp)) {
        int flag = 0, pin = 0;
        char sta[16] = "", chan[16] = "", net[16] = "", loc[16] = "";
        char *p = line;

        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '\n' || *p == '\r' || *p == '#') continue;
        if (sscanf(p, "%d %d %15s %15s %15s %15s",
                   &flag, &pin, sta, chan, net, loc) < 6)
            continue;
        if (flag == 0) continue;
        if (n >= cap) break;
        out[n].pin = pin;
        snprintf(out[n].sta, sizeof(out[n].sta), "%s", sta);
        snprintf(out[n].chan, sizeof(out[n].chan), "%s", chan);
        snprintf(out[n].net, sizeof(out[n].net), "%s", net);
        snprintf(out[n].loc, sizeof(out[n].loc), "%s", loc);
        n++;
    }
    fclose(fp);
    return n;
}

static long write_chunked(FILE *fp, const StaEntry *s, double t_start,
                          double rate, const int32_t *buf, long n, int chunk)
{
    long off = 0, packets = 0;
    while (off < n) {
        long m = n - off;
        if (m > chunk) m = chunk;
        TRACE2_HEADER h;
        memset(&h, 0, sizeof(h));
        h.pinno = s->pin;
        h.nsamp = (int)m;
        h.starttime = t_start + (double)off / rate;
        h.endtime   = h.starttime + (double)(m - 1) / rate;
        h.samprate  = rate;
        snprintf(h.sta,  sizeof(h.sta),  "%s", s->sta);
        snprintf(h.net,  sizeof(h.net),  "%s", s->net);
        snprintf(h.chan, sizeof(h.chan), "%s", s->chan);
        snprintf(h.loc,  sizeof(h.loc),  "%s", s->loc);
        h.version[0]  = '2'; h.version[1]  = '0';
        h.datatype[0] = 'i'; h.datatype[1] = '4'; h.datatype[2] = '\0';
        fwrite(&h, sizeof(h), 1, fp);
        fwrite(buf + off, sizeof(int32_t), (size_t)m, fp);
        off += m;
        packets++;
    }
    return packets;
}

static long dump_sds(FILE *out, const char *root, const StaEntry *s,
                     double t0, double t1, int chunk)
{
    double day;
    long total_pkt = 0;
    int32_t *tmp = malloc((size_t)chunk * sizeof(int32_t));
    if (!tmp) return 0;

    for (day = floor(t0 / SDS_DAY) * SDS_DAY; day <= t1; day += SDS_DAY) {
        char path[1024];
        MSFileParam *msfp = NULL;
        MSRecord *msr = NULL;

        if (ewgui_sds_path(path, sizeof(path), root, s->net, s->sta,
                           s->loc, s->chan, day) != 0)
            continue;
        if (access(path, R_OK) != 0)
            continue;

        while (ms_readmsr_r(&msfp, &msr, path, 0, NULL, NULL, 1, 1, 0) == MS_NOERROR) {
            double rstart, rend, rate;
            long rn, i0, i1, count, k;

            if (!msr || !msr->datasamples || msr->samplecnt <= 0) continue;
            rate = msr->samprate;
            if (rate <= 0.0) continue;
            rstart = (double)msr_starttime(msr) / (double)HPTMODULUS;
            rn = (long)msr->samplecnt;
            rend = rstart + (double)(rn - 1) / rate;
            if (rstart > t1) break;
            if (rend < t0) continue;

            i0 = (rstart < t0) ? (long)ceil((t0 - rstart) * rate) : 0;
            i1 = (rend > t1)   ? (long)floor((t1 - rstart) * rate) : (rn - 1);
            if (i0 < 0) i0 = 0;
            if (i1 >= rn) i1 = rn - 1;
            if (i1 < i0) continue;

            count = i1 - i0 + 1;
            long pos = 0;
            while (pos < count) {
                long m = count - pos;
                if (m > chunk) m = chunk;
                for (k = 0; k < m; k++) {
                    long idx = i0 + pos + k;
                    if (msr->sampletype == 'f')
                        tmp[k] = (int32_t)llround((double)((float *)msr->datasamples)[idx]);
                    else if (msr->sampletype == 'd')
                        tmp[k] = (int32_t)llround(((double *)msr->datasamples)[idx]);
                    else
                        tmp[k] = ((int32_t *)msr->datasamples)[idx];
                }
                total_pkt += write_chunked(out, s, rstart + (double)(i0 + pos) / rate,
                                           rate, tmp, m, chunk);
                pos += m;
            }
        }
        ms_readmsr_r(&msfp, &msr, NULL, 0, NULL, NULL, 0, 0, 0);
    }
    free(tmp);
    return total_pkt;
}

int main(int argc, char **argv)
{
    const char *sds_root = NULL, *store_root = NULL, *sta_file = NULL, *out_path = NULL;
    double t0 = 0.0, t1 = 0.0;
    int chunk = 500, i;
    StaEntry stas[MAX_STA];
    int nsta;
    FILE *out;
    long total_pkt = 0, active_sta = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sds") == 0 && i + 1 < argc)        sds_root = argv[++i];
        else if (strcmp(argv[i], "--store") == 0 && i + 1 < argc) store_root = argv[++i];
        else if (strcmp(argv[i], "--sta") == 0 && i + 1 < argc)   sta_file = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc)   out_path = argv[++i];
        else if (strcmp(argv[i], "--t0") == 0 && i + 1 < argc)    t0 = strtod(argv[++i], NULL);
        else if (strcmp(argv[i], "--t1") == 0 && i + 1 < argc)    t1 = strtod(argv[++i], NULL);
        else if (strcmp(argv[i], "--chunk") == 0 && i + 1 < argc) chunk = atoi(argv[++i]);
    }
    if ((!sds_root && !store_root) || !sta_file || !out_path || t1 <= t0) {
        fprintf(stderr, "Uso: wave2traces --sds|--store <root> --sta <pick_FP.sta> "
                        "--t0 <epoch> --t1 <epoch> --out <file.traces> [--chunk 500]\n");
        return 2;
    }
    if (chunk < 1 || chunk > 1000) chunk = 500;

    nsta = load_sta(sta_file, stas, MAX_STA);
    if (nsta <= 0) { fprintf(stderr, "wave2traces: sin estaciones en %s\n", sta_file); return 2; }

    out = fopen(out_path, "wb");
    if (!out) { perror(out_path); return 1; }

    if (sds_root) {
        for (i = 0; i < nsta; i++) {
            long p = dump_sds(out, sds_root, &stas[i], t0, t1, chunk);
            if (p > 0) active_sta++;
            total_pkt += p;
        }
    } else {
        WStore *ws = NULL;
        if (wstore_open(&ws, store_root, NULL) != 0) {
            fprintf(stderr, "wave2traces: no abro store %s\n", store_root);
            fclose(out);
            return 1;
        }
        for (i = 0; i < nsta; i++) {
            WStoreTrace tr;
            memset(&tr, 0, sizeof(tr));
            if (wstore_get(ws, stas[i].sta, stas[i].net, stas[i].chan,
                           stas[i].loc, t0, t1, &tr) == 0 && tr.n > 0) {
                total_pkt += write_chunked(out, &stas[i], tr.t0, tr.samprate,
                                           tr.samples, tr.n, chunk);
                active_sta++;
                wstore_trace_free(&tr);
            }
        }
        wstore_close(ws);
    }

    fclose(out);
    fprintf(stderr, "wave2traces: %ld/%d estaciones, %ld paquetes -> %s\n",
            active_sta, nsta, total_pkt, out_path);
    return 0;
}
