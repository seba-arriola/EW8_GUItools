/*
 * test_db.c - Historial / busqueda en la base hipocentral (fase 3).
 *
 * Verifica sin GUI:
 *   - el parseo de tiempos UTC del dialogo (formato, ISO con 'T' y rechazos);
 *   - que sin DbEnvFile la capa queda DESHABILITADA pero no peta, y devuelve el
 *     motivo en `err`;
 *   - contra la base real (si `db.env` existe y responde): que una busqueda en un
 *     rango con datos devuelve origenes y los deja en el store.
 *
 * Si la base no esta disponible el bloque final se SALTA (no falla): el test
 * tiene que poder correr sin PostgreSQL.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "bpq_capi.h"
#include "ewgui/db.h"

extern void *bpq_db_ewguidb(BpqDb *d);

static int g_fail = 0;
static int g_checks = 0;
static int g_skips = 0;

#define CK(cond) do {                                                          \
    g_checks++;                                                                \
    if (!(cond)) {                                                             \
        g_fail++;                                                              \
        fprintf(stderr, "FALLA %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
    }                                                                          \
} while (0)

static double utc(int Y, int M, int D, int h, int m, int s)
{
    struct tm t;

    memset(&t, 0, sizeof(t));
    t.tm_year = Y - 1900;
    t.tm_mon = M - 1;
    t.tm_mday = D;
    t.tm_hour = h;
    t.tm_min = m;
    t.tm_sec = s;
    return (double)timegm(&t);
}

int main(void)
{
    printf("== test_db ==\n");

    /* --- 1. parseo de tiempos --- */
    {
        double t = 0.0;

        CK(bpq_db_parse_utc("2026-10-22 13:00:00", &t) == 0);
        CK(fabs(t - utc(2026, 10, 22, 13, 0, 0)) < 1e-6);
        CK(bpq_db_parse_utc("  2026-10-22T13:00:00", &t) == 0);
        CK(fabs(t - utc(2026, 10, 22, 13, 0, 0)) < 1e-6);
        CK(bpq_db_parse_utc("2026-01-01 00:00:00", &t) == 0);
        CK(fabs(t - utc(2026, 1, 1, 0, 0, 0)) < 1e-6);
        /* C1: conservar sub-segundos en timestamps PostgreSQL ISO-8601. */
        CK(bpq_db_parse_utc("2026-10-22 13:00:05.432100+00", &t) == 0);
        CK(fabs(t - (utc(2026, 10, 22, 13, 0, 5) + 0.4321)) < 1e-5);
        CK(bpq_db_parse_utc("2026-10-22T13:00:05.999", &t) == 0);
        CK(fabs(t - (utc(2026, 10, 22, 13, 0, 5) + 0.999)) < 1e-5);
        CK(bpq_db_parse_utc("2026-10-22", &t) == 0);
        CK(fabs(t - utc(2026, 10, 22, 0, 0, 0)) < 1e-6);

        CK(bpq_db_parse_utc("", &t) == -1);
        CK(bpq_db_parse_utc("basura", &t) == -1);
        CK(bpq_db_parse_utc("2026-13-01 00:00:00", &t) == -1);
        CK(bpq_db_parse_utc(NULL, &t) == -1);
        CK(bpq_db_parse_utc("2026-10-22 13:00:00", NULL) == -1);
    }

    /* --- 2. sin DbEnvFile: objeto valido, deshabilitado y con motivo --- */
    {
        BpqConfig cfg;
        BpqDb *db;
        char err[512] = "";

        memset(&cfg, 0, sizeof(cfg));
        db = bpq_db_open(&cfg, err, sizeof(err));
        CK(db != NULL);
        CK(bpq_db_available(db) == 0);
        CK(err[0] != '\0');
        CK(bpq_db_load_recent(db, &cfg, NULL, 24, err, sizeof(err)) == 0);
        CK(bpq_db_search(db, &cfg, NULL, 1.0, 2.0, 10, err, sizeof(err)) == 0);
        /* Rango invalido con conexion tampoco revienta. */
        CK(bpq_db_search(db, &cfg, NULL, 0.0, 0.0, 10, err, sizeof(err)) == 0);
        bpq_db_close(db);
        bpq_db_close(NULL);
        CK(bpq_db_available(NULL) == 0);
        CK(bpq_db_ensure_origin_picks(NULL, NULL, NULL, 0) == 0);
    }

    /* --- 2b. F1: swap de stores y carga diferida de picadas (sin BD) --- */
    {
        BpqConfig cfg;
        BpqEvents *a, *b;
        CsnhypodbpSolution s;
        CsnhypodbpPick pks[2];

        memset(&cfg, 0, sizeof(cfg));
        cfg.group_pick_tol_s = 2.0;
        cfg.group_min_match_picks = 2;
        cfg.group_max_solutions = 16;
        a = bpq_events_new(&cfg);
        b = bpq_events_new(&cfg);
        CK(a != NULL && b != NULL);

        memset(&s, 0, sizeof(s));
        s.qid = 55;
        s.mod = 163;
        s.version = 1;
        s.otime = 1700000100.0;
        s.lat = -33.5;
        s.lon = -70.6;
        s.depth = 30.0;
        s.nph = 2;
        snprintf(s.origin_id, sizeof(s.origin_id), "E55:163:1:I");
        CK(bpq_events_feed_arc_event(b, &s, 1700000105.0, "E55") == 0);
        CK(bpq_events_count(a) == 0 && bpq_events_count(b) == 1);

        bpq_events_swap(a, b);
        CK(bpq_events_count(a) == 1 && bpq_events_count(b) == 0);

        memset(pks, 0, sizeof(pks));
        snprintf(pks[0].sta, sizeof(pks[0].sta), "PB01");
        snprintf(pks[0].chan, sizeof(pks[0].chan), "HHZ");
        pks[0].phase = 'P';
        pks[0].t_pick = 1700000110.25;
        snprintf(pks[1].sta, sizeof(pks[1].sta), "PB01");
        snprintf(pks[1].chan, sizeof(pks[1].chan), "HHN");
        pks[1].phase = 'S';
        pks[1].t_pick = 1700000120.75;
        {
            const BpqEvent *ev = bpq_events_at(a, 0);
            CK(ev != NULL);
            CK(bpq_event_sol(ev, 0)->npicks == 0);
            CK(bpq_events_set_sol_picks(a, ev, 0, pks, 2) == 0);
            CK(bpq_event_sol(ev, 0)->npicks == 2);
            CK(strcmp(bpq_event_sol(ev, 0)->picks[0].sta, "PB01") == 0);
            CK(fabs(bpq_event_sol(ev, 0)->picks[1].t_pick - 1700000120.75) < 1e-6);
        }
        bpq_events_free(a);
        bpq_events_free(b);
    }

    /* --- 3. DbEnvFile inexistente --- */
    {
        BpqConfig cfg;
        BpqDb *db;
        char err[512] = "";

        memset(&cfg, 0, sizeof(cfg));
        snprintf(cfg.db_env_file, sizeof(cfg.db_env_file), "%s",
                 "/tmp/bpq_no_existe_db.env");
        db = bpq_db_open(&cfg, err, sizeof(err));
        CK(db != NULL);
        CK(bpq_db_available(db) == 0);
        CK(strstr(err, "no se pudo leer") != NULL);
        bpq_db_close(db);
    }

    /* --- 4. contra la base real (si esta) --- */
    {
        BpqConfig cfg;
        BpqDb *db, *listener;
        BpqEvents *store;
        char err[512] = "";
        const char *env = getenv("EWGUI_DB_TEST_ENV");
        FILE *probe_f;

        if (!env || !*env) {
            probe_f = fopen("../../run_working_v8/params/db.env", "r");
            if (probe_f) {
                fclose(probe_f);
                env = "../../run_working_v8/params/db.env";
            } else {
                env = "../../run_working_v8/params/hypodb.d";
            }
        }

        memset(&cfg, 0, sizeof(cfg));
        snprintf(cfg.db_env_file, sizeof(cfg.db_env_file), "%s", env);
        cfg.group_pick_tol_s = 2.0;
        cfg.group_min_match_picks = 2;
        cfg.group_max_solutions = 16;
        cfg.max_dist_km = 500.0;

        db = bpq_db_open(&cfg, err, sizeof(err));
        CK(db != NULL);
        if (!bpq_db_available(db)) {
            g_skips++;
            printf("SKIP: base no disponible (%s)\n", err);
            bpq_db_close(db);
        } else {
            double t1 = (double)time(NULL);
            double t0 = t1 - 24 * 3600.0;
            int ne;

            CK(bpq_db_configured(db) == 1);
            store = bpq_events_new(&cfg);
            CK(store != NULL);
            ne = bpq_db_search(db, &cfg, store, t0, t1, 40, err, sizeof(err));
            CK(ne >= 0);
            CK(bpq_events_count(store) >= 0);
            CK(bpq_events_count(store) <= 40);
            if (ne > 0) {
                const BpqEvent *ev = bpq_events_at(store, 0);
                const int ncols = bpq_event_ncells();
                char cell[64] = "";
                int col, withmag = 0;

                CK(ev != NULL);
                CK(bpq_event_nsols(ev) >= 1);
                CK(bpq_event_sol(ev, 0) != NULL);
                CK(bpq_event_sol(ev, 0)->otime > 0.0);
                for (col = 0; col < ncols; col++) {
                    cell[0] = '\0';
                    bpq_event_cell(ev, col, cell, sizeof(cell));
                    if (strchr(cell, '-') && strpbrk(cell, "0123456789")) withmag++;
                    printf("celda[%d]=%s\n", col, cell);
                }
                CK(withmag >= 1);
            } else {
                printf("NOTA: el rango de prueba no devolvio eventos\n");
            }

            /* Round-trip: Confirm directo en PostgreSQL + LISTEN/NOTIFY +
             * station_magnitude + lectura en BpqEvents. */
            listener = bpq_db_open(&cfg, err, sizeof(err));
            CK(listener != NULL && bpq_db_available(listener));
            if (listener && bpq_db_available(listener)) {
                CsnhypodbpSolution csol;
                CsnhypodbpMagOut cmag;
                CsnhypodbpMagIn stas[8];
                char ceid[64] = "", coid[64] = "", cerr[512] = "";
                double now_ep = (double)time(NULL);

                /* Sembrar LISTEN en la segunda conexion antes del Confirm. */
                (void)bpq_db_poll_changes(listener, 24, now_ep);

                memset(&csol, 0, sizeof(csol));
                csol.qid = 999997;
                csol.mod = 163;
                csol.version = 2;
                csol.confirmed = 1;
                csol.manual = 1;
                csol.otime = now_ep - 60.0;
                csol.lat = -33.45;
                csol.lon = -70.66;
                csol.depth = 25.0;
                csol.rms = 0.22;
                csol.gap = 120;
                csol.nph = 2;
                csol.npicks = 2;
                snprintf(csol.picks[0].sta, sizeof(csol.picks[0].sta), "GO01");
                snprintf(csol.picks[0].net, sizeof(csol.picks[0].net), "C1");
                snprintf(csol.picks[0].chan, sizeof(csol.picks[0].chan), "HHZ");
                snprintf(csol.picks[0].loc, sizeof(csol.picks[0].loc), "--");
                csol.picks[0].phase = 'P';
                csol.picks[0].t_pick = csol.otime + 5.1;
                csol.picks[0].residual = -0.05;
                csol.picks[0].manual = 1;
                snprintf(csol.picks[1].sta, sizeof(csol.picks[1].sta), "GO02");
                snprintf(csol.picks[1].net, sizeof(csol.picks[1].net), "C1");
                snprintf(csol.picks[1].chan, sizeof(csol.picks[1].chan), "HHN");
                snprintf(csol.picks[1].loc, sizeof(csol.picks[1].loc), "--");
                csol.picks[1].phase = 'S';
                csol.picks[1].t_pick = csol.otime + 9.4;
                csol.picks[1].residual = 0.08;
                csol.picks[1].manual = 0;

                memset(&cmag, 0, sizeof(cmag));
                snprintf(cmag.ml, sizeof(cmag.ml), "4.6-2");
                cmag.nsta_readings = 2;
                cmag.sta_readings[0].kind = 0;
                snprintf(cmag.sta_readings[0].sta, 16, "GO01");
                snprintf(cmag.sta_readings[0].net, 16, "C1");
                snprintf(cmag.sta_readings[0].chan, 16, "HHN");
                snprintf(cmag.sta_readings[0].loc, 16, "--");
                cmag.sta_readings[0].amp = 10.5;
                cmag.sta_readings[0].mag = 4.55;
                cmag.sta_readings[1].kind = 0;
                snprintf(cmag.sta_readings[1].sta, 16, "GO02");
                snprintf(cmag.sta_readings[1].net, 16, "C1");
                snprintf(cmag.sta_readings[1].chan, 16, "HHE");
                snprintf(cmag.sta_readings[1].loc, 16, "--");
                cmag.sta_readings[1].amp = 11.2;
                cmag.sta_readings[1].mag = 4.65;

                CK(bpq_db_confirm(db, &cfg, NULL, &csol, "hyp2000_ring",
                                  "CHILE_POTIN", &cmag, 0,
                                  ceid, sizeof(ceid), coid, sizeof(coid),
                                  cerr, sizeof(cerr)) == 0);
                CK(strncmp(ceid, "E999997-", 8) == 0);
                CK(strstr(coid, ":163:2") != NULL);

                /* La segunda conexion debe recibir el NOTIFY sin esperar los 2 s
                 * del watermark (breve espera de red loopback TCP). */
                {
                    int got_notify = 0, tries;
                    for (tries = 0; tries < 20 && !got_notify; tries++) {
                        if (bpq_db_poll_changes(listener, 24, now_ep + 0.1) == 1) {
                            got_notify = 1;
                            break;
                        }
                        usleep(10000);
                    }
                    CK(got_notify == 1);
                }
                CK(bpq_db_mag_stations(listener, coid, 0, stas, 8) == 2);

                /* Limpieza del evento sintetico de test. */
                if (ceid[0] && bpq_db_ewguidb(db)) {
                    char sql[160];
                    snprintf(sql, sizeof(sql),
                             "DELETE FROM event WHERE event_id='%s'", ceid);
                    (void)ewguidb_exec((EwGuiDb *)bpq_db_ewguidb(db), sql);
                }
            }
            if (listener) bpq_db_close(listener);

            bpq_events_clear(store);
            CK(bpq_events_count(store) == 0);
            bpq_events_free(store);
            bpq_db_close(db);
        }
    }

    printf("== db checks=%d fallas=%d skips=%d ==\n", g_checks, g_fail, g_skips);
    return g_fail ? 1 : 0;
}
