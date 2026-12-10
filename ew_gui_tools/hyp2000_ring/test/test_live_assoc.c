/*
 * test_live_assoc.c - contrato de live_assoc + validacion de salida.
 *
 * No necesita anillos ni motor: usa iasp91 de $EW_PARAMS y estaciones
 * sinteticas. Cubre:
 *   1. P y S de un evento profundo (>60 s de P-S) se aceptan.
 *   2. Una picada 30 s fuera del tiempo predicho se rechaza.
 *   3. El ARC se construye solo con las picadas asociadas (no con el seed).
 *   4. live_check_arc rechaza nph/rms/gap invalidos y acepta uno valido.
 *   5. live_retry_exhausted aplica N_retry.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../csnloc/csnloc.h"
#include "../csnloc/live_assoc.h"
#include "../csnloc/live_refine.h"
#include "../csnhypodbp/csnhypodbp_group.h"
#include <ewgui/arc_layout.h>

static int mock_locate_identity(void *ud, const char *arc_in, int in_len,
                                char *arc_out, int out_cap, int *out_len)
{
    CsnhypodbpSolution sol;
    int k;
    (void)ud;
    if (csnhypodbp_parse_solution(arc_in, (size_t)in_len, 0, &sol) != 0)
        return -1;
    sol.rms = 0.25;
    sol.gap = 120;
    sol.nph = sol.npicks;
    for (k = 0; k < sol.npicks; k++) sol.picks[k].residual = 0.05;
    if (csnhypodbp_arc_build(&sol, sol.manual, arc_out, (size_t)out_cap) != 0)
        return -1;
    *out_len = (int)strlen(arc_out);
    return 0;
}

static int mock_rewrite_identity(void *ud, char *arc, int arc_cap, int len,
                                 const char *arc_in, int in_len)
{
    (void)ud; (void)arc; (void)arc_cap; (void)arc_in; (void)in_len;
    return len;
}

static char g_last_published_arc[16384];
static int mock_publish_capture(void *ud, const char *arc_in, int in_len,
                                const char *arc_out, int out_len)
{
    (void)ud; (void)arc_in; (void)in_len;
    if (out_len <= 0 || (size_t)out_len >= sizeof(g_last_published_arc))
        return -1;
    memcpy(g_last_published_arc, arc_out, (size_t)out_len);
    g_last_published_arc[out_len] = '\0';
    return 0;
}

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
                              else printf("ok  : %s\n", msg); } while (0)

static void set_station(StationList *st, const char *sta, double lat, double lon)
{
    memset(st, 0, sizeof(*st));
    st->n = 1;
    snprintf(st->st[0].sta, sizeof(st->st[0].sta), "%s", sta);
    st->st[0].lat = lat;
    st->st[0].lon = lon;
    /* Para lat=0 la geocentrica coincide; el test usa el ecuador. */
    st->lat_geoc_sta[0] = lat;
}

int main(void)
{
    const char *dir = getenv("EW_PARAMS");
    StationList st;
    TTModel tt;
    LiveSeed seed;
    LiveAssocCfg cfg;
    Pick picks[2];
    double tp = 0.0, ts = 0.0, resid = 0.0;
    char arc[8192];
    LivePickSet set;
    int nph = 0, i;

    if (!dir || !dir[0]) dir = "../../run_working_v8/params";
    if (TTModel_Init(&tt, dir, "iasp91", 0.0, 180.0, 0.5) != 0) {
        printf("FAIL: TTModel_Init (%s)\n", dir);
        return 1;
    }

    set_station(&st, "TST01", 0.0, 0.0);
    memset(&seed, 0, sizeof(seed));
    seed.qid = 123;
    seed.version = 1;
    seed.t0 = 1000.0;
    seed.lat = 0.0;
    seed.lon = 0.0;
    seed.depth = 300.0;

    memset(&cfg, 0, sizeof(cfg));
    cfg.lookback_sec = 300.0;
    cfg.res_p_sec = 3.0;
    cfg.res_s_sec = 5.0;

    if (TTModel_Predict(&tt, 0.0, seed.depth, CSLOC_PHASE_P, &tp, NULL) != 0 ||
        TTModel_Predict(&tt, 0.0, seed.depth, CSLOC_PHASE_S, &ts, NULL) != 0) {
        printf("FAIL: TTModel_Predict P/S\n");
        TTModel_Free(&tt);
        return 1;
    }

    /* --- 1. P y S del mismo evento profundo: ambas se aceptan --- */
    memset(picks, 0, sizeof(picks));
    snprintf(picks[0].sta, sizeof(picks[0].sta), "TST01");
    snprintf(picks[0].net, sizeof(picks[0].net), "CX");
    snprintf(picks[0].chan, sizeof(picks[0].chan), "HHZ");
    picks[0].phase = CSLOC_PHASE_P;
    snprintf(picks[0].phase_name, sizeof(picks[0].phase_name), "P");
    picks[0].t_epoch = seed.t0 + tp;
    CHECK(live_assoc_pick(&seed, &picks[0], &tt, &st, &cfg, &resid) == 1,
          "P en el tiempo predicho se acepta");
    CHECK(fabs(resid) < 1e-6, "residual P ~ 0");

    snprintf(picks[1].sta, sizeof(picks[1].sta), "TST01");
    snprintf(picks[1].net, sizeof(picks[1].net), "CX");
    snprintf(picks[1].chan, sizeof(picks[1].chan), "HHN");
    picks[1].phase = CSLOC_PHASE_S;
    snprintf(picks[1].phase_name, sizeof(picks[1].phase_name), "S");
    picks[1].t_epoch = seed.t0 + ts;
    CHECK(live_assoc_pick(&seed, &picks[1], &tt, &st, &cfg, &resid) == 1,
          "S del mismo evento profundo se acepta (P-S puede superar 60 s)");
    CHECK(fabs(resid) < 1e-6, "residual S ~ 0");

    /* --- 2. Picada de otro evento: 30 s fuera del predicho --- */
    {
        Pick bad = picks[0];

        bad.t_epoch = seed.t0 + tp + 30.0;
        CHECK(live_assoc_pick(&seed, &bad, &tt, &st, &cfg, &resid) == 0,
              "P 30 s fuera del predicho se rechaza");
    }

    /* --- 3. El ARC sale solo de las picadas asociadas --- */
    memset(&set, 0, sizeof(set));
    CHECK(live_build_arc(&seed, picks, 2, &tt, &st, &cfg,
                         arc, sizeof(arc), &set, &nph) == 0,
          "live_build_arc construye el ARC");
    CHECK(nph == 2, "ARC con 2 fases (P y S)");
    CHECK(set.n == 2 && set.hash != 0, "hash de picadas asociadas no nulo");
    {
        CsnhypodbpSolution out;

        CHECK(csnhypodbp_parse_solution(arc, strlen(arc), 163, &out) == 0,
              "ARC parseable");
        CHECK(out.npicks == 2, "el seed no aporta fases: solo las 2 asociadas");
        CHECK(out.manual == 0, "la version viva es automatica (manual=0)");
        CHECK((out.picks[0].phase == 'P' && out.picks[1].phase == 'S') ||
              (out.picks[0].phase == 'S' && out.picks[1].phase == 'P'),
              "el ARC lleva P y S");
    }

    /* --- 4. Validacion de la salida --- */
    {
        CsnhypodbpSolution s;
        LiveLocCheckCfg lc;
        LiveLocCheck chk;
        char arc2[8192];

        memset(&s, 0, sizeof(s));
        s.qid = 1;
        s.otime = 1000.0;
        s.lat = -20.0;
        s.lon = -70.0;
        s.depth = 10.0;
        s.npicks = 1;
        snprintf(s.picks[0].sta, sizeof(s.picks[0].sta), "TST01");
        snprintf(s.picks[0].chan, sizeof(s.picks[0].chan), "HHZ");
        s.picks[0].phase = 'P';
        s.picks[0].t_pick = 1010.0;

        memset(&lc, 0, sizeof(lc));
        lc.min_phases = 4;
        lc.max_rms = 2.0;
        lc.max_gap_deg = 300.0;

        s.nph = 3; s.rms = 0.8; s.gap = 200;
        CHECK(csnhypodbp_arc_build(&s, 0, arc2, sizeof(arc2)) == 0,
              "ARC invalido por nph construido");
        CHECK(live_check_arc(arc2, (int)strlen(arc2), &lc, &chk) == 0 &&
              !chk.ok && strstr(chk.why, "nph") != NULL,
              "rechaza nph < MinPhases");

        s.nph = 10; s.rms = 99.99; s.gap = 200;
        CHECK(csnhypodbp_arc_build(&s, 0, arc2, sizeof(arc2)) == 0,
              "ARC invalido por rms construido");
        CHECK(live_check_arc(arc2, (int)strlen(arc2), &lc, &chk) == 0 &&
              !chk.ok && strstr(chk.why, "rms") != NULL,
              "rechaza rms=99.99 (centinela de HYPOINVERSE)");

        s.nph = 10; s.rms = 0.8; s.gap = 350;
        CHECK(csnhypodbp_arc_build(&s, 0, arc2, sizeof(arc2)) == 0,
              "ARC invalido por gap construido");
        CHECK(live_check_arc(arc2, (int)strlen(arc2), &lc, &chk) == 0 &&
              !chk.ok && strstr(chk.why, "gap") != NULL,
              "rechaza gap > MaxGapDeg");

        s.nph = 10; s.rms = 0.8; s.gap = 200;
        CHECK(csnhypodbp_arc_build(&s, 0, arc2, sizeof(arc2)) == 0,
              "ARC valido construido");
        CHECK(live_check_arc(arc2, (int)strlen(arc2), &lc, &chk) == 0 &&
              chk.ok, "acepta rms/nph/gap validos");

        /* Con los filtros en 0, nph<=0 y el centinela 99.99 siguen invalidos. */
        lc.min_phases = 0; lc.max_rms = 0.0; lc.max_gap_deg = 0.0;

        s.nph = 0; s.rms = 0.8; s.gap = 200;
        CHECK(csnhypodbp_arc_build(&s, 0, arc2, sizeof(arc2)) == 0,
              "ARC nph=0 construido");
        CHECK(live_check_arc(arc2, (int)strlen(arc2), &lc, &chk) == 0 &&
              !chk.ok && strstr(chk.why, "nph") != NULL,
              "nph=0 se rechaza aunque min_phases=0");

        s.nph = 10; s.rms = 99.99; s.gap = 200;
        CHECK(csnhypodbp_arc_build(&s, 0, arc2, sizeof(arc2)) == 0,
              "ARC centinela construido");
        CHECK(live_check_arc(arc2, (int)strlen(arc2), &lc, &chk) == 0 &&
              !chk.ok && strstr(chk.why, "centinela") != NULL,
              "rms=99.99 se rechaza aunque max_rms=0");

        s.nph = 10; s.rms = 0.8; s.gap = 350;
        CHECK(csnhypodbp_arc_build(&s, 0, arc2, sizeof(arc2)) == 0,
              "ARC gap=350 construido");
        CHECK(live_check_arc(arc2, (int)strlen(arc2), &lc, &chk) == 0 &&
              chk.ok, "gap=350 se acepta con max_gap_deg=0 (filtro off)");
    }

    /* --- 5. N_retry --- */
    CHECK(live_retry_exhausted(4, 5) == 0, "4 de 5 intentos: continua");
    CHECK(live_retry_exhausted(5, 5) == 1, "5 de 5 intentos: se detiene");
    CHECK(live_retry_exhausted(1, 0) == 1, "N_retry=0: se detiene al primer fallo");

    /* --- 6. ARC sembrado: las fases del seed son el nucleo del ARC --- */
    {
        StationList st3;
        CsnhypodbpPick sp[3];
        char arcs[8192];
        LivePickSet ss;
        int ns = 0;

        memset(&st3, 0, sizeof(st3));
        st3.n = 3;
        memset(sp, 0, sizeof(sp));
        for (i = 0; i < 3; i++) {
            snprintf(st3.st[i].sta, sizeof(st3.st[i].sta), "TS%d", i);
            st3.st[i].lat = 0.0;
            st3.st[i].lon = (double)i;
            st3.lat_geoc_sta[i] = 0.0;

            snprintf(sp[i].sta, sizeof(sp[i].sta), "TS%d", i);
            snprintf(sp[i].net, sizeof(sp[i].net), "CX");
            snprintf(sp[i].chan, sizeof(sp[i].chan), "HHZ");
            sp[i].phase = 'P';
            sp[i].t_pick = seed.t0 + tp + 0.5 * (double)i;
            sp[i].residual = NAN;
        }

        memset(&ss, 0, sizeof(ss));
        CHECK(live_build_arc_seeded(&seed, sp, 3, NULL, 0, &tt, &st3, &cfg,
                                    arcs, sizeof(arcs), &ss, &ns) == 0,
              "ARC sembrado se construye sin picadas del buffer");
        CHECK(ns == 3, "el ARC lleva las 3 fases del seed");

        /* Estaciones que NO estan en LiveStations: se conservan. El motor las
           salta con "SKIP PHASE CARD", pero descartarlas aqui puede dejar el
           ARC por debajo del minimo y el evento se pierde sin intentarlo. */
        {
            CsnhypodbpPick sx[2];
            int nx = 0;

            memset(sx, 0, sizeof(sx));
            snprintf(sx[0].sta, sizeof(sx[0].sta), "ZZ01");
            snprintf(sx[0].net, sizeof(sx[0].net), "CX");
            snprintf(sx[0].chan, sizeof(sx[0].chan), "HHZ");
            sx[0].phase = 'P';
            sx[0].t_pick = seed.t0 + tp + 1.0;
            sx[0].residual = NAN;
            snprintf(sx[1].sta, sizeof(sx[1].sta), "ZZ02");
            snprintf(sx[1].net, sizeof(sx[1].net), "CX");
            snprintf(sx[1].chan, sizeof(sx[1].chan), "HHN");
            sx[1].phase = 'S';
            sx[1].t_pick = seed.t0 + tp + 2.0;
            sx[1].residual = NAN;

            memset(&ss, 0, sizeof(ss));
            CHECK(live_build_arc_seeded(&seed, sx, 2, NULL, 0, &tt, &st3, &cfg,
                                        arcs, sizeof(arcs), &ss, &nx) == 0,
                  "seed con estaciones fuera de LiveStations se construye");
            CHECK(nx == 2, "esas fases no se descartan (el motor las salta)");
        }
    }

    /* --- 7. Poda: el veredicto del motor manda --- */
    {
        CsnhypodbpSolution in, so;
        char ain[8192], aout[8192], apr[8192];
        int n2 = 0;

        memset(&in, 0, sizeof(in));
        in.qid = 1;
        in.otime = 1000.0;
        in.lat = -20.0;
        in.lon = -70.0;
        in.depth = 10.0;
        in.npicks = 4;
        for (i = 0; i < 4; i++) {
            snprintf(in.picks[i].sta, sizeof(in.picks[i].sta), "TS%d", i);
            snprintf(in.picks[i].chan, sizeof(in.picks[i].chan), "HHZ");
            in.picks[i].phase = 'P';
            in.picks[i].t_pick = 1010.0 + (double)i;
            in.picks[i].residual = NAN;
        }
        in.nph = 4;
        CHECK(csnhypodbp_arc_build(&in, 0, ain, sizeof(ain)) == 0,
              "ARC de entrada con 4 fases");

        /* El motor uso solo 3: TS1 con residual 4 s y TS3 descartada. */
        so = in;
        so.npicks = 3;
        so.nph = 3;
        so.picks[0].residual = 0.2;
        so.picks[1].residual = 4.0;
        so.picks[2].residual = 0.1;
        CHECK(csnhypodbp_arc_build(&so, 0, aout, sizeof(aout)) == 0,
              "ARC de salida con 3 fases y residuales");

        CHECK(live_prune_arc(aout, (int)strlen(aout), ain, (int)strlen(ain),
                             3.0, 5.0, apr, sizeof(apr), &n2) == 0 && n2 == 2,
              "poda: sobreviven solo las 2 con residual <= 3 s");
        {
            CsnhypodbpSolution pr;

            CHECK(csnhypodbp_parse_solution(apr, strlen(apr), 163, &pr) == 0,
                  "ARC podado parseable");
            CHECK(pr.npicks == 2 &&
                  strcmp(pr.picks[0].sta, "TS0") == 0 &&
                  strcmp(pr.picks[1].sta, "TS2") == 0,
                  "poda: quedan TS0 y TS2 (fuera TS1 por residual y TS3 por descartada)");
        }
    }

    /* --- 8. H-03: acarreo de centesimas en otime (.997) y minutos lat/lon --- */
    {
        CsnhypodbpSolution s8, p8;
        char arc8[4096];

        memset(&s8, 0, sizeof(s8));
        s8.qid = 888;
        s8.version = 2;
        s8.otime = 1600000079.997; /* redondea a 1600000080.00 sin escribir "100" */
        s8.lat = -33.99999;        /* redondea a -34d 00.00' sin escribir "6000" */
        s8.lon = -70.99999;        /* redondea a -71d 00.00' sin escribir "6000" */
        s8.depth = 45.12;
        s8.nph = 4;
        s8.gap = 180;
        s8.rms = 0.31;
        s8.npicks = 1;
        snprintf(s8.picks[0].sta, sizeof(s8.picks[0].sta), "TST01");
        snprintf(s8.picks[0].chan, sizeof(s8.picks[0].chan), "HHZ");
        s8.picks[0].phase = 'P';
        s8.picks[0].t_pick = 1600000090.07;

        CHECK(csnhypodbp_arc_build(&s8, 0, arc8, sizeof(arc8)) == 0,
              "H-03: csnhypodbp_arc_build con .997s y .99999 deg");
        CHECK(csnhypodbp_parse_solution(arc8, strlen(arc8), 163, &p8) == 0,
              "H-03: ARC resultante parsea sin desplazamiento");
        CHECK(fabs(p8.otime - 1600000080.00) < 0.005,
              "H-03: otime 59.997/79.997 acarrea limpio al segundo/minuto siguiente");
        CHECK(fabs(p8.lat - (-34.0)) < 0.001 && fabs(p8.lon - (-71.0)) < 0.001,
              "H-03: minutos 59.9994' acarrean limpio al grado siguiente");
    }

    /* --- 9. H-02: ewgui_arc_normalize_phase_time con KP>=10000, KP<0 y KS --- */
    {
        CsnhypodbpSolution base, parsed;
        char arc9[4096];
        char *nl1, *nl2, *p1, *p2;
        struct tm tm_ref;
        time_t t_base;

        memset(&tm_ref, 0, sizeof(tm_ref));
        tm_ref.tm_year = 2026 - 1900;
        tm_ref.tm_mon  = 0;  /* Jan */
        tm_ref.tm_mday = 1;
        tm_ref.tm_hour = 23;
        tm_ref.tm_min  = 59;
        tm_ref.tm_sec  = 50;
        t_base = timegm(&tm_ref); /* 2026-01-01 23:59:50 UTC */

        memset(&base, 0, sizeof(base));
        base.qid = 902;
        base.otime = (double)t_base;
        base.lat = -30.0;
        base.lon = -71.0;
        base.depth = 25.0;
        base.nph = 3;
        base.npicks = 3;

        snprintf(base.picks[0].sta, sizeof(base.picks[0].sta), "FAR1");
        snprintf(base.picks[0].net, sizeof(base.picks[0].net), "C1");
        snprintf(base.picks[0].chan, sizeof(base.picks[0].chan), "HHZ");
        base.picks[0].phase = 'P';
        base.picks[0].t_pick = (double)t_base + 10.0;

        snprintf(base.picks[1].sta, sizeof(base.picks[1].sta), "NEAR");
        snprintf(base.picks[1].net, sizeof(base.picks[1].net), "C1");
        snprintf(base.picks[1].chan, sizeof(base.picks[1].chan), "HHZ");
        base.picks[1].phase = 'P';
        base.picks[1].t_pick = (double)t_base + 5.0;

        snprintf(base.picks[2].sta, sizeof(base.picks[2].sta), "FARS");
        snprintf(base.picks[2].net, sizeof(base.picks[2].net), "C1");
        snprintf(base.picks[2].chan, sizeof(base.picks[2].chan), "HHE");
        base.picks[2].phase = 'S';
        base.picks[2].t_pick = (double)t_base + 20.0;

        CHECK(csnhypodbp_arc_build(&base, 0, arc9, sizeof(arc9)) == 0,
              "H-02: ARC base construido");
        nl1 = strchr(arc9, '\n');
        nl2 = nl1 ? strchr(nl1 + 1, '\n') : NULL;
        p1  = nl2 ? (nl2 + 1) : NULL;                   /* FAR1 P */
        p2  = p1  ? (p1 + 2 * 115) : NULL;              /* NEAR P */
        if (p1 && p2) {
            char *p3 = p2 + 2 * 115;                    /* FARS S */
            /* Simular salida cruda de HYPOINVERSE:
               1) FAR1 P en 202601012359 + 10534 cs -> 2026-01-02 00:00:45.34
               2) NEAR P en 202601020000 +   -25 cs -> 2026-01-01 23:59:59.75
               3) FARS S en 202601012359 con KS=12540 en cols 41..45 (NSHIF) */
            memcpy(p1 + 17, "20260101235910534", 17);
            ewgui_arc_normalize_phase_time(p1);

            memcpy(p2 + 17, "202601020000  -25", 17);
            ewgui_arc_normalize_phase_time(p2);

            memcpy(p3 + 17, "20260101235906540", 17); /* KP viejo sin NSHIF */
            memcpy(p3 + 41, "12540", 5);              /* KS real con NSHIF  */
            p3[46] = 'S';
            ewgui_arc_normalize_phase_time(p3);
        }
        CHECK(csnhypodbp_parse_solution(arc9, strlen(arc9), 163, &parsed) == 0 &&
              parsed.npicks == 3,
              "H-02: las 3 tarjetas (KP>=10000, KP<0 y KS) parsean sin perderse");
        /* 23:59:00 + 105.34 s = t_base - 50 + 105.34 = t_base + 55.34 */
        CHECK(fabs(parsed.picks[0].t_pick - ((double)t_base + 55.34)) < 0.005,
              "H-02: KP=10534 cruza medianoche a 00:00:45.34 (sin truncar a 10.05)");
        /* 00:00:00 - 0.25 s = t_base + 10 - 0.25 = t_base + 9.75 */
        CHECK(fabs(parsed.picks[1].t_pick - ((double)t_base + 9.75)) < 0.005,
              "H-02: KP=-25 retrocede limpio a 23:59:59.75");
        /* 23:59:00 + 125.40 s = t_base - 50 + 125.40 = t_base + 75.40 */
        CHECK(fabs(parsed.picks[2].t_pick - ((double)t_base + 75.40)) < 0.005,
              "H-02: tarjeta S usa KS(K) actualizado por NSHIF");
    }

    /* --- 10. H-04: live_refine_prefer bloquea picks confirmados frente a PICK_RING --- */
    {
        StationList st2;
        LiveRefineOps ops;
        LiveRefine *lr;
        CsnhypodbpSolution conf_sol, pub_sol;
        char conf_arc[4096];
        double tp2 = 0.0;
        Pick auto_p1, auto_p2, auto_p3;

        memset(&st2, 0, sizeof(st2));
        st2.n = 3;
        snprintf(st2.st[0].sta, sizeof(st2.st[0].sta), "TST01");
        st2.st[0].lat = 0.0; st2.st[0].lon = 0.0; st2.lat_geoc_sta[0] = 0.0;
        snprintf(st2.st[1].sta, sizeof(st2.st[1].sta), "TST02");
        st2.st[1].lat = 0.0; st2.st[1].lon = 1.0; st2.lat_geoc_sta[1] = 0.0;
        snprintf(st2.st[2].sta, sizeof(st2.st[2].sta), "TST03");
        st2.st[2].lat = 0.0; st2.st[2].lon = 2.0; st2.lat_geoc_sta[2] = 0.0;

        CHECK(TTModel_Predict(&tt, 1.0, seed.depth, CSLOC_PHASE_P, &tp2, NULL) == 0,
              "H-04: TTModel_Predict TST02");

        memset(&conf_sol, 0, sizeof(conf_sol));
        conf_sol.qid = 555;
        conf_sol.version = 3;
        conf_sol.otime = seed.t0;
        conf_sol.lat = seed.lat;
        conf_sol.lon = seed.lon;
        conf_sol.depth = seed.depth;
        conf_sol.nph = 1;
        conf_sol.rms = 0.2;
        conf_sol.gap = 150;
        conf_sol.npicks = 1;
        snprintf(conf_sol.picks[0].sta, sizeof(conf_sol.picks[0].sta), "TST01");
        snprintf(conf_sol.picks[0].net, sizeof(conf_sol.picks[0].net), "CX");
        snprintf(conf_sol.picks[0].chan, sizeof(conf_sol.picks[0].chan), "HHZ");
        conf_sol.picks[0].phase = 'P';
        /* Tiempo picado a mano por el analista (+1.25 s respecto de IASP91). */
        conf_sol.picks[0].t_pick = seed.t0 + tp + 1.25;
        CHECK(csnhypodbp_arc_build(&conf_sol, 1, conf_arc, sizeof(conf_arc)) == 0,
              "H-04: ARC confirmado (byte 174 = M) construido");

        memset(&ops, 0, sizeof(ops));
        ops.locate     = mock_locate_identity;
        ops.rewrite    = mock_rewrite_identity;
        ops.publish    = mock_publish_capture;
        ops.stations   = &st2;
        ops.tt         = &tt;
        ops.assoc      = cfg;
        ops.check.min_phases = 2;
        ops.check.max_rms    = 2.0;
        ops.recalc_sec = 10;
        ops.max_iter   = 1;
        ops.n_retry    = 2;
        ops.max_events = 8;
        ops.tag        = "test_h04";

        lr = live_refine_new(&ops);
        CHECK(lr != NULL, "H-04: motor vivo creado");
        if (lr) {
            live_refine_prefer(lr, conf_arc, (int)strlen(conf_arc), 163);

            /* Pick automatico en TST01 con residual ~0 en IASP91 (intentaria
               pisar la picada manual si no estuviera bloqueada) + pick nuevo
               en TST02. */
            memset(&auto_p1, 0, sizeof(auto_p1));
            snprintf(auto_p1.sta, sizeof(auto_p1.sta), "TST01");
            snprintf(auto_p1.net, sizeof(auto_p1.net), "CX");
            snprintf(auto_p1.chan, sizeof(auto_p1.chan), "HHZ");
            auto_p1.phase = CSLOC_PHASE_P;
            snprintf(auto_p1.phase_name, sizeof(auto_p1.phase_name), "P");
            auto_p1.t_epoch = seed.t0 + tp + 0.01;
            live_refine_add_pick(lr, &auto_p1);

            memset(&auto_p2, 0, sizeof(auto_p2));
            snprintf(auto_p2.sta, sizeof(auto_p2.sta), "TST02");
            snprintf(auto_p2.net, sizeof(auto_p2.net), "CX");
            snprintf(auto_p2.chan, sizeof(auto_p2.chan), "HHZ");
            auto_p2.phase = CSLOC_PHASE_P;
            snprintf(auto_p2.phase_name, sizeof(auto_p2.phase_name), "P");
            auto_p2.t_epoch = seed.t0 + tp2;
            live_refine_add_pick(lr, &auto_p2);

            g_last_published_arc[0] = '\0';
            CHECK(live_refine_tick(lr, (time_t)(seed.t0 + 50)) == 1,
                  "H-04: tick 1 publica solucion combinada");
            CHECK(csnhypodbp_parse_solution(g_last_published_arc,
                                            strlen(g_last_published_arc),
                                            163, &pub_sol) == 0 &&
                  pub_sol.npicks == 2,
                  "H-04: solucion lleva TST01 (confirmada) + TST02 (nueva)");
            CHECK(fabs(pub_sol.picks[0].t_pick - (seed.t0 + tp + 1.25)) < 0.01,
                  "H-04: tick 1 preserva intacta la picada confirmada de TST01");

            /* Tick 2: llega TST03 para forzar otra pasada tras ev->seed = refined
               y comprobar que TST01 sigue protegida en ticks subsiguientes. */
            {
                double tp3 = 0.0;
                (void)TTModel_Predict(&tt, 2.0, seed.depth, CSLOC_PHASE_P, &tp3, NULL);
                memset(&auto_p3, 0, sizeof(auto_p3));
                snprintf(auto_p3.sta, sizeof(auto_p3.sta), "TST03");
                snprintf(auto_p3.net, sizeof(auto_p3.net), "CX");
                snprintf(auto_p3.chan, sizeof(auto_p3.chan), "HHZ");
                auto_p3.phase = CSLOC_PHASE_P;
                snprintf(auto_p3.phase_name, sizeof(auto_p3.phase_name), "P");
                auto_p3.t_epoch = seed.t0 + tp3;
                live_refine_add_pick(lr, &auto_p3);
            }
            g_last_published_arc[0] = '\0';
            CHECK(live_refine_tick(lr, (time_t)(seed.t0 + 70)) == 1 &&
                  csnhypodbp_parse_solution(g_last_published_arc,
                                            strlen(g_last_published_arc),
                                            163, &pub_sol) == 0 &&
                  pub_sol.npicks == 3 &&
                  fabs(pub_sol.picks[0].t_pick - (seed.t0 + tp + 1.25)) < 0.01,
                  "H-04: tick 2 mantiene protegida TST01 tras ev->seed = refined");

            live_refine_free(lr);
        }
    }

    TTModel_Free(&tt);
    if (fails) { printf("\n%d FALLOS\n", fails); return 1; }
    printf("\nOK test_live_assoc\n");
    return 0;
}
