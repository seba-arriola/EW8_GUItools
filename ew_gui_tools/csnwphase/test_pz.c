#include "csnwphase.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

/*
 * Prepara un run dir mínimo con dos canales reales para que
 * tests/test_pz_engine.sh lo pase por el binario REAL del motor
 * (make_resp_lookup_table) y compruebe el id de coeffs_rec_lut.
 *
 * Uso: test_pz <dir>
 */

static const char *resp_dir(void)
{
    const char *d = getenv("CSNWPHASE_RESP_DIR");

    return (d && d[0]) ? d : "/mnt/d/resources/csnmags/responses";
}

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

static char *slurp_pz(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;

    assert(f);
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    assert(buf);
    assert(fread(buf, 1, (size_t)n, f) == (size_t)n);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

/* Unitarios autosuficientes (H-04, H-07): ceros implicitos en (0,0), CONSTANT
 * obligatorio y preferencia por <STA>_<CHAN>_<NET>_<LOC>.pz cuando existe. */
static void test_pz_unit(void)
{
    const char *udir = "/tmp/csnwphase_pz_unit";
    char rdir[512], odir[512], pfile[600], out[1200];
    CsnwphaseCfg cfg;
    FILE *f;
    char *txt;

    snprintf(rdir, sizeof(rdir), "%s/resp", udir);
    snprintf(odir, sizeof(odir), "%s/out", udir);
    mkdir_p(rdir);
    mkdir_p(odir);

    csnwphase_cfg_defaults(&cfg);
    snprintf(cfg.resp_dir, sizeof(cfg.resp_dir), "%s", rdir);

    /* 1) ZEROS 3 con 0 filas explicitas (todos en el origen) + espacios. */
    snprintf(pfile, sizeof(pfile), "%s/TSTA_HHZ_C1.pz", rdir);
    f = fopen(pfile, "w");
    assert(f);
    fprintf(f, "* comentario SAC PZ estandar\n");
    fprintf(f, "  ZEROS 3\n");
    fprintf(f, "  POLES 2\n");
    fprintf(f, "  -3.700400e-02  3.701600e-02\n");
    fprintf(f, "  -3.700400e-02 -3.701600e-02\n");
    fprintf(f, "  CONSTANT 5.0e+08\n");
    fclose(f);
    assert(csnwphase_pz_write(&cfg, odir, "C1", "TSTA", "HHZ", "", out,
                              sizeof(out)) == 0);
    txt = slurp_pz(out);
    assert(strstr(txt, "CONSTANT 5.000000000e+17\n") != NULL);
    assert(strstr(txt, "ZEROS 3\n0.000000e+00 0.000000e+00\n"
                       "0.000000e+00 0.000000e+00\n"
                       "0.000000e+00 0.000000e+00\n") != NULL);
    free(txt);

    /* 2) ZEROS 3 con 1 cero fuera del origen + 2 ceros implicitos en (0,0). */
    snprintf(pfile, sizeof(pfile), "%s/TSTB_HHZ_C1.pz", rdir);
    f = fopen(pfile, "w");
    assert(f);
    fprintf(f, "ZEROS 3\n-5.032000e+02 0.000000e+00\n");
    fprintf(f, "POLES 1\n-1.000000e+00 0.000000e+00\n");
    fprintf(f, "CONSTANT 2.0e+08\n");
    fclose(f);
    assert(csnwphase_pz_write(&cfg, odir, "C1", "TSTB", "HHZ", "", out,
                              sizeof(out)) == 0);
    txt = slurp_pz(out);
    assert(strstr(txt, "ZEROS 3\n-5.032000e+02 0.000000e+00\n"
                       "0.000000e+00 0.000000e+00\n"
                       "0.000000e+00 0.000000e+00\n") != NULL);
    free(txt);

    /* 3) Sin CONSTANT -> debe fallar (-1), nunca asumir 1.0. */
    snprintf(pfile, sizeof(pfile), "%s/BAD_HHZ_C1.pz", rdir);
    f = fopen(pfile, "w");
    assert(f);
    fprintf(f, "ZEROS 2\n0.0 0.0\n0.0 0.0\nPOLES 1\n-1.0 0.0\n");
    fclose(f);
    assert(csnwphase_pz_write(&cfg, odir, "C1", "BAD", "HHZ", "", out,
                              sizeof(out)) == -1);

    /* 4) Preferencia por .pz especifico de location (_10.pz sobre generico). */
    snprintf(pfile, sizeof(pfile), "%s/LCO_HHZ_IU.pz", rdir);
    f = fopen(pfile, "w");
    assert(f);
    fprintf(f, "ZEROS 2\nPOLES 1\n-1.0 0.0\nCONSTANT 5.45e+09\n");
    fclose(f);
    snprintf(pfile, sizeof(pfile), "%s/LCO_HHZ_IU_10.pz", rdir);
    f = fopen(pfile, "w");
    assert(f);
    fprintf(f, "ZEROS 2\nPOLES 1\n-1.0 0.0\nCONSTANT 1.98e+09\n");
    fclose(f);
    assert(csnwphase_pz_write(&cfg, odir, "IU", "LCO", "HHZ", "10", out,
                              sizeof(out)) == 0);
    txt = slurp_pz(out);
    assert(strstr(txt, "CONSTANT 1.980000000e+18\n") != NULL);
    free(txt);
    printf("pz unitarios (ceros implicitos, CONSTANT y _LOC): ok\n");
}

int main(int argc, char **argv)
{
    CsnwphaseCfg cfg;
    CsnwphaseInput in;
    const char *dir = (argc > 1) ? argv[1] : "/tmp/csnwphase_pz";
    char data[512], path[1200], err[256];
    FILE *f;

    test_pz_unit();

    snprintf(data, sizeof(data), "%s/DATA", dir);
    mkdir_p(data);

    csnwphase_cfg_defaults(&cfg);
    snprintf(cfg.resp_dir, sizeof(cfg.resp_dir), "%s", resp_dir());

    /* Dos canales reales del repo (sin location -> "--" como en el motor). */
    if (csnwphase_pz_write(&cfg, data, "C1", "AC06", "BHZ", "", path,
                           sizeof(path)) != 0) {
        fprintf(stderr, "test_pz: falta %s/AC06_BHZ_C1.pz (¿respuestas no generadas?)\n",
                cfg.resp_dir);
        return 2;
    }
    printf("pz1: %s\n", path);

    if (csnwphase_pz_write(&cfg, data, "C1", "AF02", "HHN", "", path,
                           sizeof(path)) != 0) {
        fprintf(stderr, "test_pz: falta %s/AF02_HHN_C1.pz\n", cfg.resp_dir);
        return 2;
    }
    printf("pz2: %s\n", path);

    /* pz_fil_list: como `ls DATA/SAC_PZs*` del flujo real (lleva el prefijo
       DATA/; pzfile2id cuenta guiones bajos, así que el prefijo no estorba). */
    snprintf(path, sizeof(path), "%s/pz_fil_list", dir);
    f = fopen(path, "w");
    assert(f);
    fprintf(f, "DATA/SAC_PZs_C1_AC06_BHZ_--_2000.001_2100.001\n");
    fprintf(f, "DATA/SAC_PZs_C1_AF02_HHN_--_2000.001_2100.001\n");
    assert(fclose(f) == 0);

    /* i_master: make_resp_lookup_table sólo lee IDEC_3 de aquí. */
    memset(&in, 0, sizeof(in));
    in.year = 2015;
    in.month = 9;
    in.day = 16;
    in.hour = 22;
    in.minute = 54;
    in.second = 32.0;
    in.latitude = -31.573;
    in.longitude = -71.674;
    in.depth_km = 25.0;
    in.magnitude = 8.3;
    snprintf(in.location, sizeof(in.location), "Chile");
    assert(csnwphase_prep_write(&cfg, &in, dir, err, sizeof(err)) == 0);

    printf("run dir listo: %s\n", dir);
    printf("ALL CSNWPHASE PZ PREP OK\n");
    return 0;
}
