#include "csnwphase.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * Verifica que i_master y CMTSOLUTION son BYTE A BYTE iguales a los que
 * produce el generador del CSN. Los fixtures se generan con el Python original
 * (tools/gen_fixtures.sh -> tests/data/); si faltan, corre `make fixtures`.
 *
 * También verifica la tabla de parámetros (misma fuente de verdad que i_master).
 */

#define DATA_DIR "tests/data"

static char *read_file(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    if (len)
        *len = n;
    return buf;
}

/* Compara y, si difieren, muestra ambas versiones con marcas de fin de línea. */
static void diff_or_die(const char *what, const char *got, const char *want)
{
    if (strcmp(got, want) == 0) {
        printf("  %s: identico al fixture (%zu bytes)\n", what, strlen(want));
        return;
    }

    fprintf(stderr, "FALLO: %s NO coincide con el generador del CSN\n", what);
    fprintf(stderr, "--- nuestro ---\n%s--- fixture ---\n%s", got, want);
    assert(0 && "fixture mismatch");
}

static void fixture_test(const char *fixture, const char *got, const char *what)
{
    char path[512];
    char *want;
    const char *dir = getenv("CSNWPHASE_DATA_DIR");

    if (!dir || !dir[0])
        dir = DATA_DIR;
    snprintf(path, sizeof(path), "%s/%s", dir, fixture);
    want = read_file(path, NULL);
    if (!want) {
        fprintf(stderr,
                "FALTA el fixture %s: genera los fixtures con "
                "`make -C ew_gui_tools/csnwphase fixtures`\n", path);
        assert(0 && "fixture ausente");
    }
    diff_or_die(what, got, want);
    free(want);
}

static void fill_input(CsnwphaseInput *in)
{
    memset(in, 0, sizeof(*in));
    in->year = 2015;
    in->month = 9;
    in->day = 16;
    in->hour = 22;
    in->minute = 54;
    in->second = 32.0;
    in->latitude = -31.573;
    in->longitude = -71.674;
    in->depth_km = 25.0;
    in->magnitude = 8.3;
    snprintf(in->location, sizeof(in->location), "Chile");
    snprintf(in->event_id, sizeof(in->event_id), "E1-20150916225432");
    snprintf(in->origin_id, sizeof(in->origin_id), "E1-20150916225432:162");
}

/* AC-5: t0 en epoch UTC independiente de TZ, y parseo de la celda de tiempo. */
static void test_epoch_utc(void)
{
    CsnwphaseInput in;
    double expected = 1442444072.0;      /* 2015-09-16 22:54:32 UTC */

    assert(csnwphase_epoch_utc(2015, 9, 16, 22, 54, 32.0) == expected);

    /* timegm NO consulta TZ: el mismo instante da el mismo epoch con otra TZ. */
    setenv("TZ", "America/Santiago", 1);
    tzset();
    assert(csnwphase_epoch_utc(2015, 9, 16, 22, 54, 32.0) == expected);
    setenv("TZ", "Asia/Tokyo", 1);
    tzset();
    assert(csnwphase_epoch_utc(2015, 9, 16, 22, 54, 32.0) == expected);

    /* Parseo de la celda (mismo formato que muestra la tabla) y del 'T' de la CLI. */
    memset(&in, 0, sizeof in);
    assert(csnwphase_time_parse("2015-09-16 22:54:32.00", &in) == 0);
    assert(in.year == 2015 && in.month == 9 && in.day == 16 && in.hour == 22 &&
           in.minute == 54 && in.second == 32.0);
    assert(in.origin_epoch == expected);
    assert(csnwphase_time_parse("2015-09-16T22:54:32", &in) == 0);
    assert(in.origin_epoch == expected);

    /* Texto invalido: -1 y no se aplica nada a medias. */
    in.origin_epoch = -1.0;
    assert(csnwphase_time_parse("16/09/2015 22:54", &in) == -1);
    assert(csnwphase_time_parse("2015-13-16 22:54:32", &in) == -1);
    assert(csnwphase_time_parse("", &in) == -1);
    assert(in.origin_epoch == -1.0);
    printf("  t0 UTC (sin TZ) y parseo de la celda ok\n");
}

/* AC-6: tabla de bandas por magnitud (i_master.py:31-40) y half duration. */
static void test_band_table(void)
{
    static const struct {
        double mag, cf1, cf2;
    } t[] = {
        { 6.49, 0.0067, 0.02   },
        { 6.50, 0.004,  0.01   },
        { 6.99, 0.004,  0.01   },
        { 7.00, 0.002,  0.0083 },
        { 7.49, 0.002,  0.0083 },
        { 7.50, 0.0017, 0.0067 },
        { 7.99, 0.0017, 0.0067 },
        { 8.00, 0.001,  0.005  },
        { 8.50, 0.001,  0.005  },
    };
    double prev = -1.0;
    size_t i;

    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        double cf1 = -1.0, cf2 = -1.0;

        csnwphase_band_for_magnitude(t[i].mag, &cf1, &cf2);
        assert(cf1 == t[i].cf1 && cf2 == t[i].cf2);
    }

    /* La half duration crece con la magnitud y reproduce cmtsolution.py
     * (Illapel 8.3 -> 39.2809 s, el del fixture). */
    for (i = 0; i < 10; i++) {
        double hd = csnwphase_half_duration(5.0 + (double)i);

        assert(hd > prev);
        prev = hd;
    }
    assert(fabs(csnwphase_half_duration(8.3) - 39.2809) < 0.001);
    printf("  banda por magnitud y half duration ok\n");
}

/* AC-6b: ts2 del barrido de time-shift por magnitud (wp_grid_search.py:173-185,
 * via `GsTsAuto`). Antes era un tope fijo de 30 s para toda magnitud, que se
 * quedaba corto para M>7 (la half duration de un 8.3 es 39.28 s). */
static void test_ts_max_table(void)
{
    static const struct {
        double mag, ts_max;
    } t[] = {
        { 6.00,  30.0 },   /* mag <= 7 -> 30 s */
        { 7.00,  30.0 },
        { 7.01, 100.0 },   /* mag <= 8 -> 100 s */
        { 8.00, 100.0 },
        { 8.01, 168.0 },   /* mag > 8 -> 168 s */
        { 9.50, 168.0 },
    };
    size_t i;

    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        assert(csnwphase_ts_max_for_magnitude(t[i].mag) == t[i].ts_max);

        {
            CsnwphaseCfg cfg;

            csnwphase_cfg_defaults(&cfg);
            assert(csnwphase_ts_max_effective(&cfg, t[i].mag) == t[i].ts_max);
            cfg.gs_ts_auto = 0;
            cfg.gs_ts_max = 45.0;
            assert(csnwphase_ts_max_effective(&cfg, t[i].mag) == 45.0);
        }
    }

    assert(csnwphase_half_duration(8.3) > 30.0);
    printf("  ts2 del grid search por magnitud ok\n");
}

/* Filas ordenadas del panel de resultado (contrato de la GUI Qt). */
static void test_result_rows(void)
{
    static const char *want[] = {
        "Mw", "M0 [N·m]", "Centroide lat [deg]", "Centroide lon [deg]",
        "Profundidad [km]", "Time shift [s]", "Half duration [s]",
        "Plano nodal 1 (strike/dip/rake)", "Plano nodal 2 (strike/dip/rake)",
        "Estaciones usadas", "RMS global", "Eigenvalues", "Convergencia"
    };
    CsnwphaseOut o;
    CsnwphaseResultRow rows[24];
    int n = 0, i;

    memset(&o, 0, sizeof o);
    assert(csnwphase_result_rows(&o, rows, 24, &n) == 0 && n == 0);

    o.ok = 1;
    o.converged = 1;
    o.mw = 8.83;
    o.m0 = 1.2e23;
    o.lat = -31.573;
    o.lon = -71.674;
    o.depth_km = 25.0;
    o.t_shift_s = 6.0;
    o.half_dur_s = 39.28;
    o.have_planes = 1;
    o.strike1 = 136.6; o.dip1 = 50.5; o.rake1 = 48.6;
    o.strike2 = 10.9;  o.dip2 = 54.7; o.rake2 = 128.7;
    o.n_used = 14;
    o.global_rms = 0.00011;
    o.eig[0] = 1.0; o.eig[1] = 0.5; o.eig[2] = -0.2;

    assert(csnwphase_result_rows(&o, rows, 24, &n) == 0);
    assert(n == (int)(sizeof(want) / sizeof(want[0])));
    for (i = 0; i < n; i++)
        assert(strcmp(rows[i].label, want[i]) == 0);
    assert(strcmp(rows[0].value, "8.83") == 0);
    assert(strcmp(rows[7].value, "136.6 / 50.5 / 48.6") == 0);
    assert(strcmp(rows[9].value, "14") == 0);
    assert(strcmp(rows[12].value, "sí") == 0);

    /* Sin Wmag y sin planos: se dice, no se inventa. */
    o.converged = 0;
    o.have_planes = 0;
    assert(csnwphase_result_rows(&o, rows, 24, &n) == 0);
    assert(strcmp(rows[0].value, "—") == 0);
    assert(strcmp(rows[7].value, "(no declarados)") == 0);
    assert(strcmp(rows[12].value, "no (sin Wmag en el log)") == 0);

    printf("  filas del resultado y ts efectivo ok\n");
}

int main(void)
{
    CsnwphaseCfg cfg;
    CsnwphaseInput in;
    CsnwphaseParamRow rows[CSNWPHASE_MAX_PARAMS];
    char i_master[8192], cmt[8192];
    char err[256];
    int i, n;

    printf("csnwphase: tests de preparacion del run dir\n");

    csnwphase_cfg_defaults(&cfg);
    fill_input(&in);

    /* El fixture se generó con seed="-" (SEED sólo lo usa extract.csh). */
    snprintf(cfg.seed_ref, sizeof(cfg.seed_ref), "-");

    assert(csnwphase_i_master_text(&cfg, &in, i_master, sizeof(i_master)) > 0);
    assert(csnwphase_cmt_text(&cfg, &in, cmt, sizeof(cmt)) > 0);

    fixture_test("i_master_illapel.txt", i_master, "i_master");
    fixture_test("cmt_illapel.txt", cmt, "CMTSOLUTION");

    /* La banda de i_master debe coincidir con la que anuncia la tabla. */
    {
        const char *line = strstr(i_master, "filt_cf1:");
        const char *v = strstr(i_master, "filt_cf2:");
        assert(line && v);
        assert(strstr(line, "0.001") != NULL);   /* mag 8.3 -> 0.001 - 0.005 */
        assert(strstr(v, "0.005") != NULL);
    }

    /* Tabla de parámetros: cubre hipocentro, banda, ventanas y screening. */
    assert(csnwphase_params_build(&cfg, &in, rows, CSNWPHASE_MAX_PARAMS, &n) == 0);
    assert(n >= 18);

    {
        /* Filas editables: nombre -> campo y valor mostrado (AC-4). */
        static const struct {
            const char *name;
            int         field;
            const char *value;
        } want[] = {
            { "origen t0 (UTC)",           CSNWPHASE_PF_ORIGIN_TIME,
              "2015-09-16 22:54:32.00" },
            { "latitud [deg]",             CSNWPHASE_PF_LAT,        "-31.5730" },
            { "longitud [deg]",            CSNWPHASE_PF_LON,        "-71.6740" },
            { "profundidad [km]",          CSNWPHASE_PF_DEPTH,      "25.00" },
            { "magnitud semilla",          CSNWPHASE_PF_MAGNITUDE,  "8.30" },
            { "ventana de ondas pre [s]",  CSNWPHASE_PF_WIN_PRE,    "300" },
            { "ventana de ondas post [s]", CSNWPHASE_PF_WIN_POST,   "900" },
            { "screening RMS (-th)",       CSNWPHASE_PF_SCREEN_TH,  "2" },
            { "screening ratio (-nr)",     CSNWPHASE_PF_SCREEN_NR,  "2" },
            { "DMIN [deg]",                CSNWPHASE_PF_DMIN,       "5" },
            { "DMAX [deg]",                CSNWPHASE_PF_DMAX,       "50" },
        };
        int have_band = 0, have_half = 0, have_gf = 0, nedit = 0, nderv = 0;
        size_t w;

        for (i = 0; i < n; i++) {
            if (strcmp(rows[i].name, "banda de inversion [Hz]") == 0) {
                have_band = 1;
                assert(strcmp(rows[i].value, "0.001 - 0.005") == 0);
                /* Derivada de la magnitud: NO editable, si derivada. */
                assert(rows[i].field == CSNWPHASE_PF_NONE);
                assert(rows[i].derived == 1);
            }
            if (strcmp(rows[i].name, "half duration [s]") == 0) {
                char want_half[32];

                have_half = 1;
                snprintf(want_half, sizeof want_half, "%.2f",
                         csnwphase_half_duration(in.magnitude));
                assert(strcmp(rows[i].value, want_half) == 0);
                assert(rows[i].field == CSNWPHASE_PF_NONE);
                assert(rows[i].derived == 1);
            }
            if (strcmp(rows[i].name, "GF_PATH (base de Green)") == 0) {
                have_gf = 1;
                assert(rows[i].field == CSNWPHASE_PF_NONE);
            }
            if (strcmp(rows[i].name, "grid search ts [s] (min paso max)") == 0) {
                char want_ts[64];

                snprintf(want_ts, sizeof want_ts, "%g %g %g", cfg.gs_ts_min,
                         cfg.gs_ts_dt,
                         csnwphase_ts_max_effective(&cfg, in.magnitude));
                assert(strcmp(rows[i].value, want_ts) == 0);
                assert(rows[i].derived == 1);   /* GsTsAuto 1 */
            }
            if (rows[i].field != CSNWPHASE_PF_NONE)
                nedit++;
            if (rows[i].derived)
                nderv++;
        }
        assert(have_band && have_half && have_gf);
        assert(nedit == (int)(sizeof(want) / sizeof(want[0])));
        assert(nderv == 3);   /* banda + half duration + ts (GsTsAuto 1) */

        for (w = 0; w < sizeof(want) / sizeof(want[0]); w++) {
            int found = 0;

            for (i = 0; i < n && !found; i++) {
                if (strcmp(rows[i].name, want[w].name) != 0)
                    continue;
                found = 1;
                assert(rows[i].field == want[w].field);
                assert(strcmp(rows[i].value, want[w].value) == 0);
            }
            if (!found) {
                fprintf(stderr, "FALTA la fila editable %s\n", want[w].name);
                assert(0 && "fila editable ausente");
            }
        }

        /* DMIN/DMAX van PEGADAS a los demas editables: justo despues del
           screening y antes del derivado de la magnitud. La fila combinada de
           solo lectura que habia antes ya no existe. */
        {
            int i_scnr = -1, i_dmin = -1, i_dmax = -1, i_band = -1;

            for (i = 0; i < n; i++) {
                if (strcmp(rows[i].name, "screening ratio (-nr)") == 0) i_scnr = i;
                if (strcmp(rows[i].name, "DMIN [deg]") == 0) i_dmin = i;
                if (strcmp(rows[i].name, "DMAX [deg]") == 0) i_dmax = i;
                if (strcmp(rows[i].name, "banda de inversion [Hz]") == 0) i_band = i;
                assert(strcmp(rows[i].name, "DMIN / DMAX [deg]") != 0);
            }
            assert(i_dmin == i_scnr + 1);
            assert(i_dmax == i_dmin + 1);
            assert(i_band == i_dmax + 1);
        }
    }

    /* Las filas de grid search siguen presentes y son de solo lectura. */
    assert(strstr(i_master, "DMIN:       5.0") != NULL);
    assert(strstr(i_master, "DMAX:       50.0") != NULL);
    assert(strstr(i_master, "GFDIR:   ./GF") != NULL);
    assert(strstr(i_master, "IDEC_2:  2 280  0.1") != NULL);
    assert(strstr(i_master, "IDEC_3:  0.001  0.1  100  0.03") != NULL);
    assert(strstr(i_master, "WP_WIN:  0. 15.0 12.0") != NULL);

    /* prep_write deja los dos archivos en el run dir. */
    assert(csnwphase_prep_write(&cfg, &in, "/tmp/csnwphase_prep", err,
                                sizeof(err)) == 0);
    {
        char *a = read_file("/tmp/csnwphase_prep/i_master", NULL);
        char *b = read_file("/tmp/csnwphase_prep/CMTSOLUTION", NULL);
        assert(a && b);
        assert(strcmp(a, i_master) == 0);
        assert(strcmp(b, cmt) == 0);
        free(a);
        free(b);
    }

    /* AC4: el run dir se crea con TODOS sus padres. El panel `Mww` usa
       `MwwWorkDir/<id>-<fecha>`, que cuelga de un directorio que puede no
       existir en la primera corrida: con un mkdir de un solo nivel la
       preparacion fallaba y el panel se quedaba "sin resultado" sin decir por que. */
    {
        char *c;

        assert(csnwphase_prep_write(&cfg, &in,
                                    "/tmp/csnwphase_prep_parent/aaa/bbb/run",
                                    err, sizeof(err)) == 0);
        c = read_file("/tmp/csnwphase_prep_parent/aaa/bbb/run/i_master", NULL);
        assert(c);
        free(c);
    }

    /* Un run dir imposible (colgando de un fichero) falla CON mensaje. */
    assert(csnwphase_prep_write(&cfg, &in, "/tmp/csnwphase_prep/i_master/x",
                                err, sizeof(err)) != 0);
    assert(err[0] != '\0');

    /* H-10: WP_WIN con decimales en los 3 campos no genera doble punto ni falla
     * selfcheck por truncamiento %.1f. */
    {
        CsnwphaseCfg c2 = cfg;
        char im2[4096];

        c2.wpwin[0] = 0.5;
        c2.wpwin[1] = 15.25;
        c2.wpwin[2] = 12.75;
        assert(csnwphase_i_master_text(&c2, &in, im2, sizeof(im2)) > 0);
        assert(strstr(im2, "WP_WIN:  0.5 15.25 12.75\n") != NULL);
        assert(csnwphase_i_master_selfcheck(&c2, im2, err, sizeof(err)) == 0);
    }

    /* H-14: WinPre < IDEC_2 preevent recorta automaticamente preevent en
     * i_master, selfcheck y tabla de parametros; DMIN >= DMAX se rechaza. */
    {
        CsnwphaseCfg c3 = cfg;
        char im3[4096];

        c3.win_pre_sec = 120;
        assert(csnwphase_i_master_text(&c3, &in, im3, sizeof(im3)) > 0);
        assert(strstr(im3, "IDEC_2:  2 120  0.1\n") != NULL);
        assert(csnwphase_i_master_selfcheck(&c3, im3, err, sizeof(err)) == 0);

        c3.dmin_deg = 55.0;
        c3.dmax_deg = 50.0;
        assert(csnwphase_prep_write(&c3, &in, "/tmp/csnwphase_prep", err,
                                    sizeof(err)) != 0);
        assert(err[0] != '\0');
    }

    test_epoch_utc();
    test_band_table();
    test_ts_max_table();
    test_result_rows();
    printf("ALL CSNWPHASE PREP TESTS PASSED\n");
    return 0;
}
