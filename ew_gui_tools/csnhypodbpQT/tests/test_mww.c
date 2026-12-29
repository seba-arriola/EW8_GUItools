/*
 * test_mww.c - Panel Mww (fase 6.3): semilla, tabla de parametros (rango y
 * parseo de cada celda), invariante "un fallo nunca es mudo", playera y guardado
 * del tensor sin origin.
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <cairo.h>

#include "bpq_capi.h"
#include "bpq_internal.h"
#include "csnwphase.h"   /* solo el test: enum de campos (ui/ no lo ve) */

static int g_checks, g_fail;

#define CK(c) do {                                                    \
        g_checks++;                                                    \
        if (!(c)) {                                                    \
            g_fail++;                                                  \
            fprintf(stderr, "FALLA %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                              \
    } while (0)

static int find_field(const BpqMwwParamRow *rows, int n, int field)
{
    for (int i = 0; i < n; i++)
        if (rows[i].field == field) return i;
    return -1;
}

static const char *find_name(const BpqMwwParamRow *rows, int n,
                             const char *name)
{
    for (int i = 0; i < n; i++)
        if (strcmp(rows[i].name, name) == 0) return rows[i].value;
    return NULL;
}

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");

    if (!f) return;
    fputs(text, f);
    fclose(f);
}

/* Rundir sintetico minimo: el CMT final y el log del grid search que parsea
 * `csnwphase_parse`. Con `big_engine` deja ademas un `o_wpinversion` grande
 * para demostrar que la salida NO se trunca. */
static void make_rundir(const char *base, int big_engine)
{
    char path[512];
    FILE *f;
    int i;

    mkdir("/tmp/bpq_mww_test", 0777);
    mkdir(base, 0777);
    snprintf(path, sizeof path, "%s/LOG", base);
    mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/xy_WCMTSOLUTION", base);
    write_file(path,
               " PDE 2015  9 16 22 54 32.00 -31.5730  -71.6740  25.0 8.3 8.3 Chile\n"
               "time shift: 6.0\n"
               "half duration: 39.28\n"
               "latitude: -31.5730\n"
               "longitude: -71.6740\n"
               "depth: 25.0\n"
               "Mrr: 1.0e+23\n"
               "Mtt: -0.5e+23\n"
               "Mpp: -0.5e+23\n"
               "Mrt: 0.1e+23\n"
               "Mrp: -0.2e+23\n"
               "Mtp: 0.3e+23\n");
    snprintf(path, sizeof path, "%s/LOG/gs_o_wpinversion.log", base);
    write_file(path,
               " Wmag:       8.83 ;\n"
               " Wmom: 1.2e+23 ;\n"
               " n_used_rec: 14\n"
               " W_eigenvalues: 1.0e+23 0.5e+23 -0.2e+23\n"
               " W_bestnodal planes: 136.6 50.5 48.6 10.9 54.7 128.7\n"
               " global_rms: 0.00011\n"
               "stat: PB01\n"
               "stat: PB02\n");
    if (!big_engine) return;
    snprintf(path, sizeof path, "%s/o_wpinversion", base);
    f = fopen(path, "w");
    if (!f) return;
    for (i = 0; i < 6000; i++)
        fprintf(f, "linea %05d: 1.23456789e+00 -9.87654321e-01 relleno\n", i);
    fclose(f);
}

int main(void)
{
    BpqConfig cfg;
    BpqMww *m;
    BpqMwwParamRow rows[BPQ_MWW_MAX_ROWS];
    CsnhypodbpSolution sol;
    char err[512] = "";
    int n, i, mag_idx, t0_idx;

    /* --- 1. sin configuracion no hay panel -------------------------------- */
    CK(bpq_mww_new(NULL, err, sizeof(err)) == NULL);
    CK(err[0] != '\0');

    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.mww_config_file, sizeof(cfg.mww_config_file), "%s", "csnwphase.d");
    snprintf(cfg.mww_workdir, sizeof(cfg.mww_workdir), "%s", "/tmp/bpq_mww_test");

    m = bpq_mww_new(&cfg, err, sizeof(err));
    if (!m) {
        /* Sin csnwphase.d a mano (cwd/EW_PARAMS): el test no falla, se salta. */
        printf("== mww checks=%d fallas=%d skips=1 (%s) ==\n", g_checks + 1,
               g_fail, err);
        return g_fail ? 1 : 0;
    }
    CK(bpq_mww_seeded(m) == 0);
    CK(bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS) == 0);          /* sin semilla no hay tabla */
    CK(bpq_mww_run(m, 1, err, sizeof(err)) == NULL);
    CK(err[0] != '\0');

    /* --- 2. semilla: origen + hipocentro + magnitud ----------------------- */
    memset(&sol, 0, sizeof(sol));
    sol.otime = 1700000000.75;
    sol.lat = -24.35;
    sol.lon = -67.73;
    sol.depth = 120.0;
    sol.qid = 1234;
    sol.mod = 0;
    sol.version = 2;
    sol.nph = 12;
    CK(bpq_mww_seed(m, NULL, 6.5, err, sizeof(err)) == 0);
    CK(err[0] != '\0');
    /* Sin magnitud: NO falla; usa MinMagnitude del .d (default 6.0), como la
     * GTK. La tabla debe tener una magnitud positiva. */
    CK(bpq_mww_seed(m, &sol, NAN, err, sizeof(err)) == 1);
    n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
    CK(n > 0);
    for (i = 0; i < n; i++)
        if (rows[i].field == 5) CK(atof(rows[i].value) > 0.0);
    CK(bpq_mww_seed(m, &sol, 6.5, err, sizeof(err)) == 1);
    CK(bpq_mww_seeded(m) == 1);
    CK(strstr(bpq_mww_rundir(m), "E1234_2_") != NULL);
    CK(strncmp(bpq_mww_rundir(m), "/tmp/bpq_mww_test/", 18) == 0);

    /* --- 3. tabla de parametros (misma fuente que i_master y el run.sh) --- */
    n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
    CK(n > 0);
    {
        int found_mag = -1, found_t0 = -1, found_dmin = -1, found_dmax = -1;
        int editable = 0;

        for (i = 0; i < n; i++) {
            CK(rows[i].name[0] != '\0');
            CK(rows[i].value[0] != '\0');
            if (rows[i].field != 0) editable++;
            if (strstr(rows[i].name, "mag") || strstr(rows[i].name, "Mag") ||
                strstr(rows[i].name, "MAG"))
                found_mag = i;
            if (strstr(rows[i].name, "t0") || strstr(rows[i].name, "origen"))
                found_t0 = i;
            if (strstr(rows[i].name, "Dmin") || strstr(rows[i].name, "dmin"))
                found_dmin = i;
            if (strstr(rows[i].name, "Dmax") || strstr(rows[i].name, "dmax"))
                found_dmax = i;
        }
        CK(found_mag >= 0);
        CK(found_t0 >= 0);
        CK(editable == 11);              /* t0 + 10 numericos, como la GTK */
        if (found_mag >= 0)
            CK(strstr(rows[found_mag].value, "6.5") != NULL);
        if (found_t0 >= 0) {
            CK(strstr(rows[found_t0].value, "2023") != NULL);
            /* fmod(otime, 60) = 20.75: se conserva la fraccion. */
            CK(strstr(rows[found_t0].value, "20.75") != NULL);
        }
        (void)found_dmin;
        (void)found_dmax;
        /* Orden de la tabla: el mismo que `csnwphase_params_build` (GTK). */
        CK(strcmp(rows[0].name, "evento") == 0);
        CK(strcmp(rows[1].name, "origin_id (semilla)") == 0);
        CK(strcmp(rows[2].name, "origen t0 (UTC)") == 0);
        CK(strcmp(rows[3].name, "latitud [deg]") == 0);
        CK(strcmp(rows[4].name, "longitud [deg]") == 0);
        CK(strcmp(rows[5].name, "profundidad [km]") == 0);
        CK(strcmp(rows[6].name, "magnitud semilla") == 0);
        CK(strcmp(rows[7].name, "ventana de ondas pre [s]") == 0);
        CK(strcmp(rows[8].name, "ventana de ondas post [s]") == 0);
        CK(strcmp(rows[9].name, "screening RMS (-th)") == 0);
        CK(strcmp(rows[10].name, "screening ratio (-nr)") == 0);
        CK(strcmp(rows[11].name, "DMIN [deg]") == 0);
        CK(strcmp(rows[12].name, "DMAX [deg]") == 0);
    }
    t0_idx = -1;
    for (i = 0; i < n; i++)
        if (strstr(rows[i].name, "t0") || strstr(rows[i].name, "origen"))
            t0_idx = i;
    CK(t0_idx >= 0);

    /* --- 4. celdas: rango y parseo (nunca un prefijo a medias) ------------ */
    {
        double lo = 0.0, hi = 0.0;

        CK(bpq_mww_field_limits(5, &lo, &hi) == 0);   /* MAGNITUDE */
        CK(hi > lo);
        CK(bpq_mww_edit(m, 5, "7.2") == 1);
        n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
        for (i = 0; i < n; i++)
            if (rows[i].field == 5) CK(strstr(rows[i].value, "7.2") != NULL);
        /* Texto invalido: se descarta el campo (ni un prefijo a medias: vuelve
         * al valor de la semilla, no a la edicion anterior). */
        CK(bpq_mww_edit(m, 5, "9") == 1);
        CK(bpq_mww_edit(m, 5, "9abc") == 0);
        n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
        for (i = 0; i < n; i++)
            if (rows[i].field == 5) CK(strstr(rows[i].value, "6.5") != NULL);
        /* Un campo que no es editable no se toca. */
        CK(bpq_mww_edit(m, 0, "1") == 0);
        /* El t0 tambien se edita por texto (campo 1 = ORIGIN_TIME). */
        CK(bpq_mww_edit(m, 1, "no-es-fecha") == 0);
        CK(bpq_mww_edit(m, 1, "2023-11-14 22:13:20") == 1);
        n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
        for (i = 0; i < n; i++)
            if (rows[i].field == 1) CK(strstr(rows[i].value, "2023") != NULL);
        (void)t0_idx;
    }

    /* --- 4b. los 11 campos editables: valor valido -> tabla --------------- */
    {
        static const struct {
            int field;
            const char *txt;
            const char *want;
        } cases[] = {
            { CSNWPHASE_PF_ORIGIN_TIME, "2024-01-02 03:04:05.50",
              "2024-01-02 03:04:05.50" },
            { CSNWPHASE_PF_LAT,         "-33.1234", "-33.1234" },
            { CSNWPHASE_PF_LON,         "-70.5000", "-70.5000" },
            { CSNWPHASE_PF_DEPTH,       "33.25",    "33.25"    },
            { CSNWPHASE_PF_MAGNITUDE,   "7.25",     "7.25"     },
            { CSNWPHASE_PF_WIN_PRE,     "120",      "120"      },
            { CSNWPHASE_PF_WIN_POST,    "600",      "600"      },
            { CSNWPHASE_PF_SCREEN_TH,   "1.5",      "1.5"      },
            { CSNWPHASE_PF_SCREEN_NR,   "2.5",      "2.5"      },
            { CSNWPHASE_PF_DMIN,        "10",       "10"       },
            { CSNWPHASE_PF_DMAX,        "90",       "90"       },
        };
        int k;

        for (k = 0; k < (int)(sizeof(cases) / sizeof(cases[0])); k++) {
            int idx;

            CK(bpq_mww_edit(m, cases[k].field, cases[k].txt) == 1);
            n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
            idx = find_field(rows, n, cases[k].field);
            CK(idx >= 0);
            if (idx >= 0)
                CK(strcmp(rows[idx].value, cases[k].want) == 0);
        }
    }

    /* --- 4c. derivados: siguen a la magnitud, sin reconstruir la tabla ---- */
    {
        static const struct {
            const char *mag;
            const char *band;
            const char *ts;
        } d[] = {
            { "6.00", "0.0067 - 0.02",   "1 4 30"  },
            { "7.49", "0.002 - 0.0083",  "1 4 100" },
            { "7.50", "0.0017 - 0.0067", "1 4 100" },
            { "8.30", "0.001 - 0.005",   "1 4 168" },
        };
        int k;

        for (k = 0; k < (int)(sizeof(d) / sizeof(d[0])); k++) {
            const char *v;

            CK(bpq_mww_edit(m, CSNWPHASE_PF_MAGNITUDE, d[k].mag) == 1);
            n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
            v = find_name(rows, n, "banda de inversion [Hz]");
            CK(v != NULL && strcmp(v, d[k].band) == 0);
            v = find_name(rows, n, "grid search ts [s] (min paso max)");
            CK(v != NULL && strcmp(v, d[k].ts) == 0);
            CK(find_name(rows, n, "half duration [s]") != NULL);
        }
        /* Texto invalido: se destoca el campo y los derivados vuelven a la
         * semilla (6.5), no a la ultima edicion valida. */
        CK(bpq_mww_edit(m, CSNWPHASE_PF_MAGNITUDE, "9abc") == 0);
        n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
        CK(strcmp(find_name(rows, n, "banda de inversion [Hz]"),
                  "0.004 - 0.01") == 0);
        CK(strcmp(find_name(rows, n, "grid search ts [s] (min paso max)"),
                  "1 4 30") == 0);
    }

    /* --- 5. sin corrida no hay resultado, y el texto lo dice -------------- */
    CK(bpq_mww_result(m) == NULL);
    CK(bpq_mww_tensor_ready(m) == 0);
    CK(strstr(bpq_mww_summary(m), "sin resultado") != NULL);
    {
        BpqMwwResultRow rr[BPQ_MWW_MAX_ROWS];

        CK(bpq_mww_result_rows(m, rr, BPQ_MWW_MAX_ROWS) == 0);
    }
    CK(bpq_mww_save(NULL, NULL, 0, NULL, m, err, sizeof(err)) == 0);
    CK(err[0] != '\0');
    CK(bpq_mww_save(NULL, &sol, 0, NULL, m, err, sizeof(err)) == 0);
    CK(err[0] != '\0');
    /* Sin resultado de la inversion no hay nada que colgar de la BD. */
    CK(bpq_mww_save(NULL, &sol, 162, "csnloc", m, err, sizeof(err)) == 0);
    CK(err[0] != '\0');
    /* Modulo del localizador: es el `mod` del origin_id (la solucion de `locate`
     * trae mod=0). */

    /* --- 6. playera: sin mecanismo dibuja el aviso, no basura ------------- */
    {
        unsigned char *buf = (unsigned char *)calloc(160 * 160, 4);
        cairo_surface_t *sf;
        cairo_t *cr;
        int dark = 0;

        CK(buf != NULL);
        if (buf) {
            sf = cairo_image_surface_create_for_data(buf, CAIRO_FORMAT_ARGB32,
                                                     160, 160, 160 * 4);
            cr = cairo_create(sf);
            bpq_mww_ball_draw(cr, 160, 160, m);
            cairo_destroy(cr);
            cairo_surface_destroy(sf);
            for (int k = 0; k < 160 * 160; k++)
                if (buf[k * 4] < 200 || buf[k * 4 + 1] < 200 ||
                    buf[k * 4 + 2] < 200)
                    dark++;
            CK(dark > 20);               /* el texto de aviso se dibujo */
            free(buf);
        }
        CK(bpq_mww_out_raw(m) == NULL);
    }

    /* --- 7. salida completa: full_output.txt, sin el tope de 16 KB -------- */
    {
        char base[128];
        BpqMwwResultRow rr[BPQ_MWW_MAX_ROWS];

        snprintf(base, sizeof base, "/tmp/bpq_mww_test/ok_%d", (int)getpid());
        make_rundir(base, 1);
        CK(bpq_mww_load_rundir(m, base) == 1);
        CK(strcmp(bpq_mww_log_source(m), "full_output.txt") == 0);
        CK(strlen(bpq_mww_log(m)) > 200000);
        CK(strstr(bpq_mww_log(m), "linea 05999") != NULL);
        CK(strstr(bpq_mww_log(m), "===== o_wpinversion =====") != NULL);
        n = bpq_mww_result_rows(m, rr, BPQ_MWW_MAX_ROWS);
        CK(n == 13);
        CK(strcmp(rr[0].label, "Mw") == 0);
        CK(strcmp(rr[0].value, "8.83") == 0);
        CK(strcmp(rr[7].label, "Plano nodal 1 (strike/dip/rake)") == 0);
        CK(strcmp(rr[7].value, "136.6 / 50.5 / 48.6") == 0);
        CK(strcmp(rr[9].value, "14") == 0);
        CK(strcmp(rr[12].value, "sí") == 0);
        CK(bpq_mww_tensor_ready(m) == 1);
        {
            BpqMwwBallCtx snap;
            unsigned char *buf = (unsigned char *)calloc(160 * 160, 4);

            bpq_mww_ball_snapshot(m, &snap);
            CK(snap.have_out == 1 && snap.have_mt == 1);
            CK(fabs(snap.m_rr - 1.0e+23) < 1.0e+15);
            if (buf) {
                cairo_surface_t *sf = cairo_image_surface_create_for_data(
                    buf, CAIRO_FORMAT_ARGB32, 160, 160, 160 * 4);
                cairo_t *cr = cairo_create(sf);
                int dark = 0;

                bpq_mww_ball_draw_ctx(cr, 160, 160, &snap);
                cairo_destroy(cr);
                cairo_surface_destroy(sf);
                for (int k = 0; k < 160 * 160; k++)
                    if (buf[k * 4] < 200 || buf[k * 4 + 1] < 200 ||
                        buf[k * 4 + 2] < 200)
                        dark++;
                CK(dark > 100);
                free(buf);
            }
            bpq_mww_cancel(NULL);
            bpq_mww_cancel(m);
        }
    }

    /* --- 8. sin archivos del motor: run.log completo + motivo real -------- */
    {
        char base[128], path[512];
        BpqMwwResultRow rr[BPQ_MWW_MAX_ROWS];
        FILE *f;
        int k;

        snprintf(base, sizeof base, "/tmp/bpq_mww_test/fail_%d", (int)getpid());
        mkdir(base, 0777);
        snprintf(path, sizeof path, "%s/run.log", base);
        f = fopen(path, "w");
        CK(f != NULL);
        if (f) {
            for (k = 0; k < 5000; k++)
                fprintf(f, "paso %05d: salida del motor\n", k);
            fclose(f);
        }
        CK(bpq_mww_load_rundir(m, base) == 0);
        CK(strcmp(bpq_mww_log_source(m), "run.log") == 0);
        CK(strlen(bpq_mww_log(m)) > 50000);
        CK(strstr(bpq_mww_log(m), "paso 04999") != NULL);
        n = bpq_mww_result_rows(m, rr, BPQ_MWW_MAX_ROWS);
        CK(n == 2);
        CK(strcmp(rr[0].label, "Estado") == 0);
        CK(strcmp(rr[0].value, "sin resultado") == 0);
        CK(strcmp(rr[1].label, "Motivo") == 0);
        CK(rr[1].value[0] != '\0');
        CK(strstr(bpq_mww_summary(m), "sin resultado") != NULL);
    }

    /* --- 9. fallo tras input_prep (i_master+CMTSOLUTION presentes + eco de
     *        run.sh en run.log): sigue mostrando run.log y extrae el ERROR real
     *        sin falso positivo en el eco del script; :59.997 acarrea a :00.00 */
    {
        char base[128], path[512];
        BpqMwwResultRow rr[BPQ_MWW_MAX_ROWS];
        CsnhypodbpSolution s59 = sol;

        snprintf(base, sizeof base, "/tmp/bpq_mww_test/fail_prep_%d", (int)getpid());
        mkdir(base, 0777);
        snprintf(path, sizeof path, "%s/i_master", base);
        write_file(path, "EVNAME:     Chile\n");
        snprintf(path, sizeof path, "%s/CMTSOLUTION", base);
        write_file(path, " PDE 2024  7 19  1 50 47.00 -23.05 -67.98 117.0 7.4 7.4 Chile\n");
        snprintf(path, sizeof path, "%s/run.log", base);
        write_file(path,
                   "\n##### run.sh (ejecucion) #####\n"
                   "run() { n=$((n+1)); echo \"##### paso $n: $* #####\"; set +e; \"$@\"; rc=$?; \\\n"
                   "        set -e; echo \"##### paso $n: rc=$rc #####\"; return $rc; }\n"
                   "# comentario que dice aborta y ERROR pero es parte del script\n"
                   "##### fin script run.sh #####\n"
                   "##### paso 1: trim_sac_files i_master #####\n"
                   "ERROR: 0 trazas tras trim_sac_files (revisa WinPre/WinPost)\n"
                   "##### paso 1: rc=1 #####\n"
                   "##### fin run.sh (rc=1) #####\n");
        CK(bpq_mww_load_rundir(m, base) == 0);
        CK(strcmp(bpq_mww_log_source(m), "run.log") == 0);
        n = bpq_mww_result_rows(m, rr, BPQ_MWW_MAX_ROWS);
        CK(n == 2);
        CK(strstr(rr[1].value, "ERROR: 0 trazas tras trim_sac_files") != NULL);

        /* :59.997 -> :00.00 del minuto siguiente (nunca :60.00). */
        s59.otime = 1721353859.997; /* 2024-07-19 01:50:59.997 UTC */
        CK(bpq_mww_seed(m, &s59, 6.5, err, sizeof(err)) == 1);
        n = bpq_mww_rows(m, rows, BPQ_MWW_MAX_ROWS);
        CK(strstr(find_name(rows, n, "origen t0 (UTC)"), "01:51:00.00") != NULL);
        CK(strstr(find_name(rows, n, "origen t0 (UTC)"), ":60.") == NULL);
    }

    /* --- 10. cancelacion temprana (antes de entrar en bpq_mww_run) ------- */
    {
        bpq_mww_reset_cancel(m);
        bpq_mww_cancel(m);
        err[0] = '\0';
        CK(bpq_mww_run(m, 1, err, sizeof(err)) == NULL);
        CK(strcmp(err, "cancelado") == 0);
        bpq_mww_reset_cancel(m);
    }

    bpq_mww_free(m);
    printf("== mww checks=%d fallas=%d ==\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
