/*
 * AC6: la firma de picadas da un event_id estable. Soluciones del MISMO sismo
 * con qid distinto (o solapamiento >= GroupMinMatchPicks) caen en el mismo
 * evento; picadas distintas => evento distinto. Sin BD.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <rw_mag.h>

#include "hypodb_ingest.h"

static void mkpick(CsnhypodbpPick *p, const char *sta, char phase, double t)
{
    memset(p, 0, sizeof *p);
    snprintf(p->sta, sizeof p->sta, "%s", sta);
    p->phase = phase;
    p->t_pick = t;
}

int main(void)
{
    HypodbConfig cfg;
    HypodbState *st;
    CsnhypodbpSolution a, b, c, d;
    char e1[64], e2[64], e3[64], e4[64];

    memset(&cfg, 0, sizeof cfg);
    cfg.group_pick_tol_sec = 0.1;
    cfg.group_min_match_picks = 3;
    cfg.event_max_dt_sec = 300.0;

    st = hypodb_state_new(&cfg);
    assert(st);

    /* Sismo 1, 4 picadas, qid 111 */
    memset(&a, 0, sizeof a);
    a.qid = 111;
    a.otime = 1000000000.0;
    a.npicks = 4;
    mkpick(&a.picks[0], "GO01", 'P', 1000.00);
    mkpick(&a.picks[1], "GO02", 'P', 1001.00);
    mkpick(&a.picks[2], "GO03", 'P', 1002.00);
    mkpick(&a.picks[3], "GO01", 'S', 1005.00);
    assert(hypodb_assign_event(st, &a, e1, sizeof e1) == 0);
    assert(strncmp(e1, "E111-", 5) == 0);   /* E<qid>-<yyyymmddhhmmss> */

    /* Mismo sismo, qid distinto, mismas picadas -> mismo evento */
    b = a;
    b.qid = 222;
    assert(hypodb_assign_event(st, &b, e2, sizeof e2) == 0);
    assert(strcmp(e2, e1) == 0);

    /* Solapamiento parcial (>= 3 picadas) -> mismo evento */
    memset(&c, 0, sizeof c);
    c.qid = 333;
    c.npicks = 3;
    mkpick(&c.picks[0], "GO01", 'P', 1000.02);
    mkpick(&c.picks[1], "GO02", 'P', 1001.02);
    mkpick(&c.picks[2], "GO03", 'P', 1002.02);
    assert(hypodb_assign_event(st, &c, e3, sizeof e3) == 0);
    assert(strcmp(e3, e1) == 0);

    /* Otro sismo (picadas distintas) -> evento distinto */
    memset(&d, 0, sizeof d);
    d.qid = 444;
    d.npicks = 3;
    mkpick(&d.picks[0], "XX01", 'P', 2000.0);
    mkpick(&d.picks[1], "XX02", 'P', 2001.0);
    mkpick(&d.picks[2], "XX03", 'P', 2002.0);
    assert(hypodb_assign_event(st, &d, e4, sizeof e4) == 0);
    assert(strcmp(e4, "E444") == 0);
    assert(strcmp(e4, e1) != 0);

    /* Mismo qid de OTRA sesión de csnloc (~27,7 h después) y picadas distintas:
       la guarda EventMaxDtSec impide la fusión, así que es un evento nuevo y su
       id lleva otra hora. */
    {
        CsnhypodbpSolution e, e_v2;
        char e5[64], e5_v2[64];

        memset(&e, 0, sizeof e);
        e.qid = 111;
        e.otime = 1000000000.0 + 100000.0;
        e.npicks = 3;
        mkpick(&e.picks[0], "YY01", 'P', 5000.0);
        mkpick(&e.picks[1], "YY02", 'P', 5001.0);
        mkpick(&e.picks[2], "YY03", 'P', 5002.0);
        assert(hypodb_assign_event(st, &e, e5, sizeof e5) == 0);
        assert(strcmp(e5, e1) != 0);
        assert(strncmp(e5, "E111-", 5) == 0);

        /* Regresión H3: una 2.ª iteración del MISMO sismo nuevo (con otime +2 s)
           debe encontrar `e5` aunque `groups[0]` (el sismo viejo con qid=111)
           falle `same_event_in_time`. Antes solo miraba `idx[0]` y partía el
           evento creando un tercer event_id distinto. */
        e_v2 = e;
        e_v2.otime += 2.0;
        assert(hypodb_assign_event(st, &e_v2, e5_v2, sizeof e5_v2) == 0);
        assert(strcmp(e5_v2, e5) == 0);
    }

    /* Regresión H8: `hypodb_feed_pick` respeta `len` (sin depender de NUL al
       final) y acepta amplitudes con punto decimal antes de `P M`. */
    {
        const char *raw =
            "8 4 1 99 GO09.HHZ.C1.-- U0 20261010120005.120 123.45 -67.8 0.5 P M"
            "BASURA_FUERA_DE_LEN";
        size_t valid_len = strlen(raw) - strlen("BASURA_FUERA_DE_LEN");
        assert(hypodb_feed_pick(st, raw, valid_len) == 0);
        /* Truncado antes del token M -> no debe leer la M que queda fuera de len. */
        assert(hypodb_feed_pick(st, raw, valid_len - 2) == 0);
    }

    /* Regresión H3 + H9: magnitudes pendientes con desalojo FIFO (> 256 entradas)
       y deduplicación por (qid, mod, type) sin fugas de memoria. */
    {
        MAG_INFO m;
        char mbuf[512];

        for (int i = 0; i < 300; i++) {
            memset(&m, 0, sizeof m);
            snprintf(m.qid, sizeof m.qid, "%d", 900000 + i);
            m.origin_version = 163;
            snprintf(m.szmagtype, sizeof m.szmagtype, "ML");
            m.mag = 3.5;
            m.nstations = 1;
            snprintf(m.algorithm, sizeof m.algorithm, "CSNNet");
            assert(wr_mag_scnl(&m, mbuf, sizeof mbuf) == 0);
            assert(hypodb_feed_mag(st, mbuf, strlen(mbuf)) == 0);
        }
        /* Actualización repetida del mismo (qid, mod, type) pendiente */
        snprintf(m.qid, sizeof m.qid, "%d", 900299);
        m.mag = 4.0;
        assert(wr_mag_scnl(&m, mbuf, sizeof mbuf) == 0);
        assert(hypodb_feed_mag(st, mbuf, strlen(mbuf)) == 0);

        /* Magnitud con qid secundario fusionado en el grupo 1 (qid=222 -> e1) */
        snprintf(m.qid, sizeof m.qid, "222");
        m.origin_version = 162;
        assert(wr_mag_scnl(&m, mbuf, sizeof mbuf) == 0);
        assert(hypodb_feed_mag(st, mbuf, strlen(mbuf)) == 0);
    }

    /* Regresión H10: ARC con Línea 1 corta (164 bytes + '\n') no debe leer
       version/manual de la Línea 2. */
    {
        char short_arc[512];
        CsnhypodbpSolution ssol;

        memset(short_arc, ' ', 164);
        memcpy(short_arc, "2026101012000000", 16);
        memcpy(short_arc + 16, "33S4500070W660001250   4180 10  35", 34);
        memcpy(short_arc + 136, "0000777777", 10);
        short_arc[161] = '3';
        short_arc[164] = '\n';
        /* En la línea 2 colocamos dígitos y 'M' donde caerían 174 y 178..181
           si se indexara el mensaje completo sin cortar en '\n'. */
        memset(short_arc + 165, '9', 60);
        short_arc[174] = 'M';
        short_arc[225] = '\n';
        short_arc[226] = '\0';
        assert(csnhypodbp_parse_solution(short_arc, strlen(short_arc), 162,
                                         &ssol) == 0);
        assert(ssol.qid == 777777);
        assert(ssol.version == 3u);
        assert(ssol.manual == 0);
    }

    /* Politica IngestLocalSolutions 0 (estacion de trabajo) vs 1 (servidor):
     * con 0, `hypodb_feed_arc` y `hypodb_feed_mag` no ingresan soluciones
     * automaticas locales, mientras `hypodb_feed_confirmed` si persiste. */
    {
        HypodbConfig wcfg;
        HypodbState *wst;
        char arc_ws[1024];
        MAG_INFO wm;
        char wmbuf[512];

        memset(&wcfg, 0, sizeof wcfg);
        wcfg.group_pick_tol_sec = 0.1;
        wcfg.group_min_match_picks = 2;
        wcfg.event_max_dt_sec = 300.0;
        wcfg.ingest_local_configured = 1;
        wcfg.ingest_local_solutions = 0;

        wst = hypodb_state_new(&wcfg);
        assert(wst);
        assert(hypodb_state_ingest_local(wst) == 0);

        memset(arc_ws, ' ', 197);
        memcpy(arc_ws, "2026101012000000", 16);
        memcpy(arc_ws + 16, "33S4500070W660001250   4180 10  35", 34);
        memcpy(arc_ws + 136, "0000888111", 10);
        memcpy(arc_ws + 178, "0001", 4);
        arc_ws[174] = 'M';
        arc_ws[197] = '\n';
        arc_ws[198] = '\0';

        assert(hypodb_feed_arc(wst, arc_ws, strlen(arc_ws), 162, 0) == 0);
        memset(&wm, 0, sizeof wm);
        snprintf(wm.qid, sizeof wm.qid, "888111");
        wm.origin_version = 162;
        snprintf(wm.szmagtype, sizeof wm.szmagtype, "ML");
        wm.mag = 4.2;
        wm.nstations = 5;
        snprintf(wm.algorithm, sizeof wm.algorithm, "CSNNet");
        assert(wr_mag_scnl(&wm, wmbuf, sizeof wmbuf) == 0);
        assert(hypodb_feed_mag(wst, wmbuf, strlen(wmbuf)) == 0);

        /* La confirmada manual si es aceptada en modo estacion de trabajo. */
        assert(hypodb_feed_confirmed(wst, arc_ws, strlen(arc_ws), 163) == 0);

        hypodb_state_set_ingest_local(wst, 1);
        assert(hypodb_state_ingest_local(wst) == 1);
        assert(hypodb_feed_arc(wst, arc_ws, strlen(arc_ws), 162, 0) == 0);
        hypodb_state_free(wst);
    }

    hypodb_state_free(st);
    printf("ALL HYPODB GROUP EVENTS TESTS PASSED\n");
    return 0;
}
