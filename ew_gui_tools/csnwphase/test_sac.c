#include "csnwphase.h"

#include <assert.h>
#include <libmseed2.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#include <ewgui/sds.h>

/*
 * Escribe un SAC sintético (senoide de 0.05 Hz a 20 sps, 300 s) con la misma
 * geometría del evento de referencia (Illapel 2015) y una estación regional.
 * El binario REAL del motor (`saclst`) verifica después la cabecera:
 * tests/test_sac_engine.sh.
 *
 * Uso: test_sac <dir>
 */

#define NPTS 6000          /* 300 s a 20 sps */
#define RATE 20.0

static void mkdir_p(const char *path)
{
    char tmp[1024];
    char *p;

    snprintf(tmp, sizeof(tmp), "%s", path);
    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0777);
            *p = '/';
        }
    }
    mkdir(tmp, 0777);
}

static void write_mseed_cb(char *record, int reclen, void *fvoid)
{
    FILE *fp = (FILE *)fvoid;
    assert(fwrite(record, 1, (size_t)reclen, fp) == (size_t)reclen);
}

/* Unitarios de cabeceras SAC (H-12) y lectura SDS con fraccion de segundo +
 * recorte de inicio tardio + interpolacion de hueco + registro ASCII (H-01, H-09). */
static void test_sac_and_sds_unit(const char *dir)
{
    /* 1) Acimuts siempre en [0, 360) en los 4 cuadrantes. */
    {
        double dist, az, baz, gcarc;
        csnwphase_distaz(-30.0, -70.0, -25.0, -75.0, &dist, &az, &baz, &gcarc);
        assert(az >= 0.0 && az < 360.0 && baz >= 0.0 && baz < 360.0);
        csnwphase_distaz(-30.0, -70.0, -35.0, -65.0, &dist, &az, &baz, &gcarc);
        assert(az >= 0.0 && az < 360.0 && baz >= 0.0 && baz < 360.0);
    }

    /* 2) NZMSEC conserva milisegundos de start_epoch. */
    {
        float smp[4] = { 1.f, 2.f, 3.f, 4.f };
        CsnwphaseSAC ms;
        char p[1024];
        int32_t hdr[158];
        FILE *f;

        memset(&ms, 0, sizeof(ms));
        snprintf(ms.sta, sizeof(ms.sta), "TSTA");
        snprintf(ms.net, sizeof(ms.net), "C1");
        snprintf(ms.chan, sizeof(ms.chan), "HHZ");
        ms.rate = 100.0;
        ms.start_epoch = 1442444000.375;
        ms.origin_epoch = 1442444010.0;
        ms.npts = 4;
        ms.data = smp;
        snprintf(p, sizeof(p), "%s/_unit_msec.sac", dir);
        assert(csnwphase_sac_write(p, &ms) == 0);
        f = fopen(p, "rb");
        assert(f);
        assert(fread(hdr, sizeof(int32_t), 158, f) == 158);
        fclose(f);
        remove(p);
        assert(hdr[75] == 375); /* I_NZMSEC */
    }

    /* 3) SDS sintetico: inicio con fraccion .730 s (no divisible en segundos
     * enteros), inicio 2 s despues de t0, hueco interior de 5 muestras sobre
     * nivel DC 150000 y un registro ASCII intercalado. */
    {
        const char *sroot = "/tmp/csnwphase_sds_unit";
        const double base_t0 = 1721353500.0; /* 2024-07-19 01:45:00 UTC */
        const double rec1_t0 = base_t0 + 2.73; /* +2.73 s (fraccion .73!) */
        const double rate = 100.0;
        char mspath[1024], mdir[1024], *slash;
        int32_t s1[50], s2[50];
        char ascii_msg[16] = "LOG BLOCK";
        int64_t packed = 0;
        MSRecord *msr;
        FILE *fp;
        CsnwphaseCfg cfg;
        CsnwphaseWave w;
        CsnwphaseTrace tr;
        int k;

        assert(ewgui_sds_path(mspath, sizeof(mspath), sroot, "C1", "UTST", "--",
                              "HHZ", base_t0) == 0);
        snprintf(mdir, sizeof(mdir), "%s", mspath);
        slash = strrchr(mdir, '/');
        assert(slash);
        *slash = '\0';
        mkdir_p(mdir);

        for (k = 0; k < 50; k++) {
            s1[k] = 150000 + k;
            s2[k] = 150055 + k; /* tras un hueco de 5 muestras (indices 50..54) */
        }

        fp = fopen(mspath, "wb");
        assert(fp);

        /* Registro 1: 50 muestras desde base_t0 + 2.730000 s. */
        msr = msr_init(NULL);
        assert(msr);
        msr->reclen = 512;
        msr->encoding = 3; /* DE_INT32 */
        msr->byteorder = 1;
        strcpy(msr->network, "C1");
        strcpy(msr->station, "UTST");
        strcpy(msr->location, "");
        strcpy(msr->channel, "HHZ");
        msr->dataquality = 'D';
        msr->starttime = (hptime_t)llround(rec1_t0 * (double)HPTMODULUS);
        msr->samprate = rate;
        msr->datasamples = s1;
        msr->numsamples = 50;
        msr->sampletype = 'i';
        assert(msr_pack(msr, write_mseed_cb, fp, &packed, 1, 0) > 0);
        msr->datasamples = NULL;
        msr_free(&msr);

        /* Registro ASCII intercalado: no debe causar sobrelectura ni pisar. */
        msr = msr_init(NULL);
        assert(msr);
        msr->reclen = 512;
        msr->encoding = 0; /* DE_ASCII */
        msr->byteorder = 1;
        strcpy(msr->network, "C1");
        strcpy(msr->station, "UTST");
        strcpy(msr->location, "");
        strcpy(msr->channel, "HHZ");
        msr->dataquality = 'D';
        msr->starttime = (hptime_t)llround((rec1_t0 + 0.50) * (double)HPTMODULUS);
        msr->samprate = 0.0;
        msr->datasamples = ascii_msg;
        msr->numsamples = 9;
        msr->sampletype = 'a';
        assert(msr_pack(msr, write_mseed_cb, fp, &packed, 1, 0) > 0);
        msr->datasamples = NULL;
        msr_free(&msr);

        /* Registro 2: 50 muestras tras hueco de 5 muestras (rec1_t0 + 0.55 s). */
        msr = msr_init(NULL);
        assert(msr);
        msr->reclen = 512;
        msr->encoding = 3;
        msr->byteorder = 1;
        strcpy(msr->network, "C1");
        strcpy(msr->station, "UTST");
        strcpy(msr->location, "");
        strcpy(msr->channel, "HHZ");
        msr->dataquality = 'D';
        msr->starttime = (hptime_t)llround((rec1_t0 + 0.55) * (double)HPTMODULUS);
        msr->samprate = rate;
        msr->datasamples = s2;
        msr->numsamples = 50;
        msr->sampletype = 'i';
        assert(msr_pack(msr, write_mseed_cb, fp, &packed, 1, 0) > 0);
        msr->datasamples = NULL;
        msr_free(&msr);
        fclose(fp);

        csnwphase_cfg_defaults(&cfg);
        cfg.store_root[0] = '\0';
        snprintf(cfg.sds_root, sizeof(cfg.sds_root), "%s", sroot);
        cfg.sds_fallback_hours = 0;
        assert(csnwphase_wave_open(&w, &cfg) == 0);
        assert(csnwphase_wave_get(&w, "C1", "UTST", "HHZ", "--",
                                  base_t0, base_t0 + 5.0, &tr) == 1);
        /* 50 + 5 (hueco interpolado) + 50 = 105 muestras, arrancando en rec1_t0! */
        assert(tr.n == 105);
        assert(fabs(tr.t0 - rec1_t0) < 1e-6);
        assert(tr.samples[0] == 150000);
        assert(tr.samples[49] == 150049);
        /* Hueco interpolado linealmente: 150050..150054 (nunca 0!). */
        for (k = 50; k < 55; k++)
            assert(tr.samples[k] == 150000 + k);
        assert(tr.samples[55] == 150055);
        assert(tr.samples[104] == 150104);
        assert(strcmp(tr.loc, "--") == 0);

        csnwphase_trace_free(&tr);
        csnwphase_wave_close(&w);
        printf("sds unitario (fraccion .73s, recorte inicio, interpolacion hueco, ASCII): ok\n");
    }
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : "/tmp/csnwphase_sac";
    CsnwphaseSAC s;
    float *data;
    char path[1024];
    double dist, az, baz, gcarc;
    long i;

    mkdir_p(dir);

    data = malloc(NPTS * sizeof(float));
    assert(data);
    for (i = 0; i < NPTS; i++)
        data[i] = (float)(1000.0 * sin(2.0 * M_PI * 0.05 * (double)i / RATE));

    memset(&s, 0, sizeof(s));
    snprintf(s.sta, sizeof(s.sta), "AF02");
    snprintf(s.net, sizeof(s.net), "C1");
    snprintf(s.chan, sizeof(s.chan), "BHZ");
    s.loc[0] = '\0';
    s.stla = -23.0;      /* estación regional (NO la del evento) */
    s.stlo = -68.0;
    s.stel_m = 2400.0;
    s.stdp_m = 0.0;
    s.evla = -31.573;
    s.evlo = -71.674;
    s.evel_m = 0.0;
    s.evdp_km = 25.0;
    s.mag = 8.3;
    s.rate = RATE;
    s.start_epoch = 1442444000.0;   /* 2015-09-16 22:53:20 UTC */
    s.origin_epoch = s.start_epoch + 60.0;   /* o = +60 s */
    s.npts = NPTS;
    s.data = data;

    csnwphase_distaz(s.evla, s.evlo, s.stla, s.stlo, &dist, &az, &baz, &gcarc);
    printf("geometria esperada: dist=%.3f km az=%.2f baz=%.2f gcarc=%.4f\n",
           dist, az, baz, gcarc);

    snprintf(path, sizeof(path), "%s/%s.%s.%s.SAC", dir, s.net, s.sta, s.chan);
    assert(csnwphase_sac_write(path, &s) == 0);
    printf("escrito: %s\n", path);

    free(data);
    test_sac_and_sds_unit(dir);
    printf("ALL CSNWPHASE SAC PREP OK\n");
    return 0;
}
