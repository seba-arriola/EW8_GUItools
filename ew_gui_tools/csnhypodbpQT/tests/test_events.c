/*
 * test_events.c - Store de eventos: agrupacion, deduplicacion, preferida,
 * magnitudes (antes y despues del ARC), celdas y claves de orden.
 *
 * Construye las soluciones a mano (sin pasar por un ARC) para fijar los valores
 * esperados; el parseo del ARC ya lo cubre test_parse_solution del modulo GTK y
 * la agrupacion la implementa el MISMO nucleo puro (csnhypodbp_group_*).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bpq_capi.h"

static int g_fail = 0;
static int g_checks = 0;

#define CK(cond) do {                                                       \
    g_checks++;                                                             \
    if (!(cond)) {                                                          \
        g_fail++;                                                           \
        fprintf(stderr, "FALLA %s:%d  %s\n", __FILE__, __LINE__, #cond);     \
    }                                                                       \
} while (0)

static void ck_str(const char *got, const char *want, int line)
{
    g_checks++;
    if (!got || strcmp(got, want) != 0) {
        g_fail++;
        fprintf(stderr, "FALLA %s:%d  = <%s>, esperaba <%s>\n",
                __FILE__, line, got ? got : "(null)", want);
    }
}

static void ck_cell(const BpqEvent *ev, int col, const char *want, int line)
{
    char buf[64];
    bpq_event_cell(ev, col, buf, sizeof(buf));
    ck_str(buf, want, line);
}

/* Solucion sintetica con `n` picadas en las estaciones de `base`. */
static void make_sol(CsnhypodbpSolution *s, int qid, int mod, unsigned ver,
                     int nph, double rms, int manual, char sta_base)
{
    int i;
    memset(s, 0, sizeof(*s));
    s->qid = qid;
    s->mod = mod;
    s->version = ver;
    s->otime = 1700000000.0 + (double)(qid % 1000);
    s->lat = -20.123;
    s->lon = -70.456;
    s->depth = 33.4;
    s->rms = rms;
    s->nph = nph;
    s->gap = 180;
    s->manual = manual;
    s->confirmed = 0;
    s->npicks = nph;
    for (i = 0; i < nph && i < CSNHYPODBP_MAX_PICKS; i++) {
        snprintf(s->picks[i].sta, sizeof(s->picks[i].sta), "%c%02d", sta_base, i);
        snprintf(s->picks[i].chan, sizeof(s->picks[i].chan), "HHZ");
        s->picks[i].phase = 'P';
        s->picks[i].t_pick = 1700000000.0 + 10.0 * i;
        s->picks[i].weight = 0.5;
        s->picks[i].residual = NAN;
    }
}

static char *stub_getmodname(unsigned char mod)
{
    switch (mod) {
    case 162: return "MOD_CSNLOC";
    case 163: return "MOD_HYP2000_RING";
    case 164: return "MOD_NLLOC_RING";
    default:  return NULL;
    }
}

static BpqConfig make_cfg(void)
{
    BpqConfig c;
    memset(&c, 0, sizeof(c));
    c.get_mod_name = stub_getmodname;
    c.group_pick_tol_s = 0.1;
    c.group_min_match_picks = 3;
    c.group_max_solutions = 100;
    snprintf(c.modlabels[0].label, sizeof(c.modlabels[0].label), "%s", "csnloc");
    c.modlabels[0].id = 162;
    snprintf(c.modlabels[1].label, sizeof(c.modlabels[1].label), "%s", "hyp2000_ring");
    c.modlabels[1].id = 163;
    c.n_modlabels = 2;
    /* La tabla de locators decide que mods conservan el historial de
       iteraciones (live_usage=1): hyp2000_ring; csnloc no. */
    snprintf(c.locators[0].name, sizeof(c.locators[0].name), "%s", "hyp2000_ring");
    snprintf(c.locators[0].bin, sizeof(c.locators[0].bin), "%s", "hyp2000_ring");
    snprintf(c.locators[0].cfg, sizeof(c.locators[0].cfg), "%s", "hyp2000_ring.d");
    c.locators[0].mod = 163;
    c.locators[0].live_usage = 1;
    snprintf(c.locators[1].name, sizeof(c.locators[1].name), "%s", "csnloc");
    snprintf(c.locators[1].bin, sizeof(c.locators[1].bin), "%s", "csnloc");
    snprintf(c.locators[1].cfg, sizeof(c.locators[1].cfg), "%s", "csnloc.d");
    c.locators[1].mod = 162;
    c.locators[1].live_usage = 0;
    snprintf(c.locators[2].name, sizeof(c.locators[2].name), "%s", "nlloc_ring");
    snprintf(c.locators[2].bin, sizeof(c.locators[2].bin), "%s", "nlloc_ring");
    snprintf(c.locators[2].cfg, sizeof(c.locators[2].cfg), "%s", "nlloc_ring.d");
    c.locators[2].mod = 164;
    c.locators[2].live_usage = 1;
    c.n_locators = 3;
    return c;
}

int main(void)
{
    BpqConfig cfg = make_cfg();
    BpqEvents *e = bpq_events_new(&cfg);
    CsnhypodbpSolution s;
    BpqMagMsg mag;

    printf("== test_events ==\n");
    CK(e != NULL);
    if (!e) return 1;

    CK(bpq_events_count(e) == 0);
    CK(bpq_event_ncells() == 15);
    CK(bpq_origin_ncells() == 15);
    ck_str(bpq_event_header(0), "Date", __LINE__);
    ck_str(bpq_event_header(7), "ID", __LINE__);
    ck_str(bpq_event_header(14), "Est.", __LINE__);
    ck_str(bpq_origin_header(3), "Created", __LINE__);
    ck_str(bpq_origin_header(10), "ID", __LINE__);

    /* --- 1. dos soluciones del MISMO qid (162 crudo y 163 refinado) --- */
    make_sol(&s, 100, 162, 1, 4, 0.5, 0, 'A');
    CK(bpq_events_feed_arc(e, &s) == 0);
    make_sol(&s, 100, 163, 1, 12, 0.2, 0, 'A');
    CK(bpq_events_feed_arc(e, &s) == 0);

    CK(bpq_events_count(e) == 1);
    {
        const BpqEvent *ev = bpq_events_at(e, 0);
        CK(ev != NULL);
        CK(bpq_event_nsols(ev) == 2);
        /* Preferida: mas fases y menor RMS -> la de 163 (indice 1). */
        CK(bpq_event_preferred(ev) == 1);

        ck_cell(ev, 7, "0000000100", __LINE__);
        ck_cell(ev, 12, "hyp2000_ring", __LINE__);
        ck_cell(ev, 13, "1", __LINE__);
        ck_cell(ev, 14, "A", __LINE__);
        ck_cell(ev, 6, "12", __LINE__);
        ck_cell(ev, 3, "33", __LINE__);          /* %.0f */
        ck_cell(ev, 4, "0.2", __LINE__);         /* %.1f */
        ck_cell(ev, 1, "20.12S", __LINE__);
        ck_cell(ev, 2, "70.46W", __LINE__);
        {
            char buf[64];
            bpq_event_cell(ev, 0, buf, sizeof(buf));
            CK(strlen(buf) == 19);               /* YYYY-MM-DD HH:MM:SS */
            CK(buf[4] == '-' && buf[10] == ' ' && buf[13] == ':');
        }
        /* Sin magnitudes todavia: "-". */
        ck_cell(ev, 8, "-", __LINE__);
        ck_cell(ev, 11, "-", __LINE__);

        /* Origenes: la 162 se llama csnloc y la 163 hyp2000. */
        {
            char buf[64];
            bpq_origin_cell(ev, 0, 0, buf, sizeof(buf));
            ck_str(buf, "csnloc", __LINE__);
            bpq_origin_cell(ev, 1, 0, buf, sizeof(buf));
            ck_str(buf, "hyp2000_ring", __LINE__);
            bpq_origin_cell(ev, 1, 2, buf, sizeof(buf));
            ck_str(buf, "A", __LINE__);
            bpq_origin_cell(ev, 0, 3, buf, sizeof(buf));
            CK(strlen(buf) == 19);               /* Created */
            bpq_origin_cell(ev, 0, 10, buf, sizeof(buf));
            ck_str(buf, "0000000100", __LINE__);
        }

        /* Claves de orden. */
        CK(bpq_event_sort_kind(0) == 1);         /* Date */
        CK(bpq_event_sort_kind(12) == 0);        /* Mod: texto */
        CK(bpq_event_sort_num(ev, 7) == 100.0);
        CK(bpq_event_sort_num(ev, 1) < -20.0);   /* Lat: valor crudo */
        CK(fabs(bpq_event_sort_num(ev, 3) - 33.4) < 1e-9);
    }

    /* --- 2. deduplicacion por (qid, mod, version) --- */
    make_sol(&s, 100, 163, 1, 13, 0.15, 0, 'A');
    CK(bpq_events_feed_arc(e, &s) == 0);
    CK(bpq_events_count(e) == 1);
    {
        const BpqEvent *ev = bpq_events_at(e, 0);
        CK(bpq_event_nsols(ev) == 2);            /* no se duplico */
        ck_cell(ev, 6, "13", __LINE__);          /* se actualizo */
        ck_cell(ev, 4, "0.1", __LINE__);         /* %.1f de 0.15 -> 0.1 */
    }

    /* --- 3. evento distinto -> grupo nuevo --- */
    make_sol(&s, 200, 162, 1, 5, 0.4, 0, 'X');
    CK(bpq_events_feed_arc(e, &s) == 0);
    CK(bpq_events_count(e) == 2);

    /* --- 4. qid distinto pero firma compatible -> MISMO grupo --- */
    make_sol(&s, 300, 163, 1, 5, 0.3, 0, 'X');
    CK(bpq_events_feed_arc(e, &s) == 0);
    CK(bpq_events_count(e) == 2);                /* agrupo por firma, no creo otro */
    {
        const BpqEvent *ev = bpq_events_at(e, 1);
        CK(bpq_event_nsols(ev) == 2);
    }

    /* --- 5. magnitud DESPUES del ARC --- */
    memset(&mag, 0, sizeof(mag));
    mag.qid = 100; mag.mod = 163; mag.value = 3.4; mag.nsta = 5;
    snprintf(mag.type, sizeof(mag.type), "%s", "ML");
    CK(bpq_events_feed_mag(e, &mag) == 0);
    {
        const BpqEvent *ev = bpq_events_at(e, 0);
        char buf[64];
        ck_cell(ev, 8, "3.4-5", __LINE__);       /* Ml */
        ck_cell(ev, 9, "-", __LINE__);           /* Mwp sin dato */
        CK(fabs(bpq_event_sort_num(ev, 8) - 3.4) < 1e-9);
        /* La magnitud llega a la solucion 163, no a la 162. */
        bpq_event_sol_cell(ev, 0, 8, buf, sizeof(buf));
        ck_str(buf, "-", __LINE__);
        bpq_event_sol_cell(ev, 1, 8, buf, sizeof(buf));
        ck_str(buf, "3.4-5", __LINE__);
    }

    /* --- 6. magnitud ANTES del ARC (queda pendiente y se aplica) --- */
    memset(&mag, 0, sizeof(mag));
    mag.qid = 400; mag.mod = 162; mag.value = 4.1; mag.nsta = 7;
    snprintf(mag.type, sizeof(mag.type), "%s", "Mb");
    CK(bpq_events_feed_mag(e, &mag) == 0);
    CK(bpq_events_count(e) == 2);                /* solo pendiente: no crea grupo */
    make_sol(&s, 400, 162, 1, 6, 0.3, 0, 'Q');
    CK(bpq_events_feed_arc(e, &s) == 0);
    CK(bpq_events_count(e) == 3);
    {
        const BpqEvent *ev = bpq_events_at(e, 2);
        ck_cell(ev, 10, "4.1-7", __LINE__);      /* Mb */
    }

    /* --- 7. una version nueva del MISMO mod reemplaza la fila, no la duplica:
       la tabla Origins muestra UNA solucion por (qid, mod) y la manual v2
       sustituye a la automatica v1. --- */
    make_sol(&s, 500, 162, 1, 20, 0.1, 0, 'M');
    CK(bpq_events_feed_arc(e, &s) == 0);
    make_sol(&s, 500, 162, 2, 3, 0.9, 1, 'M');   /* manual, v2 del mismo mod */
    CK(bpq_events_feed_arc(e, &s) == 0);
    {
        const BpqEvent *ev = bpq_events_at(e, 3);
        CK(bpq_event_nsols(ev) == 1);            /* una fila por (qid, mod) */
        CK(bpq_event_preferred(ev) == 0);        /* la v2 es la unica */
        ck_cell(ev, 14, "M", __LINE__);          /* y es manual */
        ck_cell(ev, 13, "2", __LINE__);          /* version vigente = 2 */
    }

    /* --- 7b. una version vieja no retrocede la solucion vigente --- */
    make_sol(&s, 500, 162, 1, 20, 0.1, 0, 'M');
    CK(bpq_events_feed_arc(e, &s) == 0);
    {
        const BpqEvent *ev = bpq_events_at(e, 3);
        CK(bpq_event_nsols(ev) == 1);
        ck_cell(ev, 13, "2", __LINE__);          /* sigue en v2 */
        ck_cell(ev, 14, "M", __LINE__);
    }

    /* --- 8. created: la BD manda su hora y el re-feed no la pisa --- */
    {
        const double c1 = 1700000000.0, c2 = 1700000123.0;
        const BpqEvent *ev;
        double before, after;

        make_sol(&s, 600, 162, 1, 6, 0.3, 0, 'Z');
        CK(bpq_events_feed_arc_at(e, &s, c1) == 0);
        ev = bpq_events_at(e, 4);
        CK(ev != NULL);
        CK(fabs(bpq_origin_sort_num(ev, 0, 3) - c1) < 1e-9);

        make_sol(&s, 600, 163, 1, 6, 0.3, 0, 'Z');
        CK(bpq_events_feed_arc_at(e, &s, c2) == 0);
        CK(bpq_event_nsols(ev) == 2);
        CK(fabs(bpq_origin_sort_num(ev, 1, 3) - c2) < 1e-9);
        {
            char a[64], b[64];

            bpq_origin_cell(ev, 0, 3, a, sizeof(a));
            bpq_origin_cell(ev, 1, 3, b, sizeof(b));
            CK(strcmp(a, b) != 0);   /* horas distintas, no el time(NULL) comun */
        }

        /* El anillo repite el MISMO ARC sin hora de creacion: se conserva. */
        CK(bpq_events_feed_arc(e, &s) == 0);
        CK(fabs(bpq_origin_sort_num(ev, 1, 3) - c2) < 1e-9);

        /* Sin epoch explicito, una solucion nueva sella la recepcion. */
        before = (double)time(NULL);
        make_sol(&s, 700, 162, 1, 5, 0.4, 0, 'Y');
        CK(bpq_events_feed_arc(e, &s) == 0);
        after = (double)time(NULL);
        ev = bpq_events_at(e, 5);
        CK(ev != NULL);
        CK(bpq_origin_sort_num(ev, 0, 3) >= before);
        CK(bpq_origin_sort_num(ev, 0, 3) <= after);
    }

    /* --- 8b. historial: un refinador con live_usage=1 conserva cada version --- */
    {
        const BpqEvent *ev;
        int gidx = bpq_events_count(e);

        make_sol(&s, 800, 163, 5, 6, 0.3, 0, 'W');
        CK(bpq_events_feed_arc(e, &s) == 0);
        make_sol(&s, 800, 163, 6, 7, 0.2, 0, 'W');
        CK(bpq_events_feed_arc(e, &s) == 0);
        ev = bpq_events_at(e, gidx);
        CK(ev != NULL);
        CK(bpq_event_nsols(ev) == 2);          /* dos iteraciones, no una */

        /* La fila viva del asociador (live_usage=0) sigue colapsando. */
        make_sol(&s, 800, 162, 1, 6, 0.3, 0, 'W');
        CK(bpq_events_feed_arc(e, &s) == 0);
        make_sol(&s, 800, 162, 2, 7, 0.2, 0, 'W');
        CK(bpq_events_feed_arc(e, &s) == 0);
        CK(bpq_event_nsols(ev) == 3);

        /* Confirmar la MISMA version es otra fila (snapshot aparte). */
        make_sol(&s, 800, 163, 6, 7, 0.2, 1, 'W');
        s.confirmed = 1;
        CK(bpq_events_feed_arc(e, &s) == 0);
        CK(bpq_event_nsols(ev) == 4);
    }

    /* --- 9. identidad por event_id: ids de otra fuente (qid=0) ---------- */
    {
        BpqEvents *h = bpq_events_new(&cfg);
        BpqMagMsg m2;

        CK(h != NULL);
        if (h) {
            /* Mismas picadas y qid 0 en los dos eventos: sin el event_id se
             * fusionaban en un solo grupo (el caso del respaldo importado). */
            make_sol(&s, 0, 0, 1, 5, 0.30, 0, 'A');
            CK(bpq_events_feed_arc_event(h, &s, 0.0, "csn2024mpmd") == 0);
            make_sol(&s, 0, 0, 1, 5, 0.20, 0, 'A');
            CK(bpq_events_feed_arc_event(h, &s, 0.0, "csn2024oboh") == 0);
            CK(bpq_events_count(h) == 2);

            /* Dos soluciones del MISMO event_id: un solo grupo. */
            make_sol(&s, 0, 1, 1, 7, 0.10, 0, 'A');
            CK(bpq_events_feed_arc_event(h, &s, 0.0, "csn2024mpmd") == 0);
            CK(bpq_events_count(h) == 2);
            CK(bpq_event_nsols(bpq_events_at(h, 0)) == 2);

            /* La magnitud de A no se aplica al grupo de B. */
            memset(&m2, 0, sizeof(m2));
            m2.value = 5.2;
            m2.nsta = 4;
            snprintf(m2.type, sizeof(m2.type), "%s", "ML");
            CK(bpq_events_feed_mag_event(h, &m2, "csn2024mpmd") == 0);
            ck_cell(bpq_events_at(h, 0), 8, "5.2-4", __LINE__);
            ck_cell(bpq_events_at(h, 1), 8, "-", __LINE__);

            /* BD (event_id) + vivo (sin event_id, mismo qid) = un grupo. */
            make_sol(&s, 500, 162, 1, 5, 0.20, 0, 'C');
            CK(bpq_events_feed_arc_event(h, &s, 0.0, "E500-20240101000000") == 0);
            make_sol(&s, 500, 163, 1, 6, 0.10, 0, 'C');
            CK(bpq_events_feed_arc(h, &s) == 0);
            CK(bpq_events_count(h) == 3);
            CK(bpq_event_nsols(bpq_events_at(h, 2)) == 2);

            /* Mismo qid con event_id distinto: dos eventos, no uno. */
            make_sol(&s, 700, 162, 1, 5, 0.20, 0, 'D');
            CK(bpq_events_feed_arc_event(h, &s, 0.0, "E700-20240101000000") == 0);
            make_sol(&s, 700, 162, 1, 6, 0.10, 0, 'D');
            CK(bpq_events_feed_arc_event(h, &s, 0.0, "E700-20250101000000") == 0);
            CK(bpq_events_count(h) == 5);

            bpq_events_free(h);
        }
    }

    /* --- 10. la capacidad la fija la busqueda (Max events) -------------- */
    {
        BpqEvents *h = bpq_events_new(&cfg);
        char eid[32];
        int i;

        CK(h != NULL);
        if (h) {
            CK(bpq_events_reserve(h, 300) == 0);
            for (i = 0; i < 300; i++) {
                snprintf(eid, sizeof(eid), "ev%04d", i);
                make_sol(&s, 0, 0, 1, 5, 0.30, 0, 'A');
                CK(bpq_events_feed_arc_event(h, &s, 0.0, eid) == 0);
            }
            CK(bpq_events_count(h) == 300);      /* > los 128 del camino vivo */
            make_sol(&s, 0, 0, 1, 5, 0.30, 0, 'A');
            CK(bpq_events_feed_arc_event(h, &s, 0.0, "ev9999") == -2);
            CK(bpq_events_count(h) == 300);
            bpq_events_clear(h);
            CK(bpq_events_count(h) == 0);
            bpq_events_free(h);
        }
    }

    /* --- 11. Fase 2: crecimiento vivo > 128, puntero estable, sol_cap > 16,
     *         eviccion, proyeccion de evento, origin_id exacto y Mww -------- */
    {
        BpqConfig c2 = make_cfg();
        c2.modlabels[2].id = 165;
        snprintf(c2.modlabels[2].label, sizeof(c2.modlabels[2].label), "MyCustom");
        c2.n_modlabels = 3;
        BpqEvents *h = bpq_events_new(&c2);
        CK(h != NULL);
        if (h) {
            int i;
            const BpqEvent *first_ptr;
            /* 1) Crecimiento automatico en vivo mas alla de 128 + puntero estable */
            make_sol(&s, 1000, 162, 1, 4, 0.4, 0, 'A');
            CK(bpq_events_feed_arc(h, &s) == 0);
            first_ptr = bpq_events_at(h, 0);
            for (i = 1; i < 200; i++) {
                int p;
                make_sol(&s, 1000 + i, 162, 1, 4, 0.4, 0, (char)('A' + (i % 26)));
                for (p = 0; p < s.npicks; p++)
                    s.picks[p].t_pick += (double)i * 1000.0;
                CK(bpq_events_feed_arc(h, &s) == 0);
            }
            CK(bpq_events_count(h) == 200);
            CK(bpq_events_at(h, 0) == first_ptr);  /* puntero estable */
            CK(bpq_event_sol(first_ptr, 0)->qid == 1000);

            /* 2) GroupMaxSolutions=100 permite >16 iteraciones de hyp2000_ring */
            for (i = 1; i <= 25; i++) {
                make_sol(&s, 1000, 163, (unsigned)i, 8, 0.2, 0, 'A');
                CK(bpq_events_feed_arc(h, &s) == 0);
            }
            CK(bpq_event_nsols(first_ptr) == 26);  /* 1 csnloc + 25 hyp2000 */
            CK(bpq_events_next_version(first_ptr, 163, 1) == 26);

            /* 3) ModuleLabel custom (165 -> MyCustom) */
            {
                char mbuf[32];
                ck_str(bpq_events_mod_label(h, 165, mbuf, sizeof(mbuf)), "MyCustom", __LINE__);
            }
            bpq_events_free(h);
        }

        /* 4) Eviccion cuando el grupo se llena y llega una confirmada */
        c2.group_max_solutions = 4;
        h = bpq_events_new(&c2);
        CK(h != NULL);
        if (h) {
            int i;
            for (i = 1; i <= 4; i++) {
                make_sol(&s, 2000, 163, (unsigned)i, 5 + i, 0.3, 0, 'B');
                CK(bpq_events_feed_arc_at(h, &s, 1700000000.0 + i) == 0);
            }
            CK(bpq_event_nsols(bpq_events_at(h, 0)) == 4);
            make_sol(&s, 2000, 163, 5, 10, 0.1, 1, 'B');
            s.confirmed = 1;
            CK(bpq_events_feed_arc_at(h, &s, 1700000100.0) == 0);
            CK(bpq_event_nsols(bpq_events_at(h, 0)) == 4);
            ck_cell(bpq_events_at(h, 0), 14, "C", __LINE__);
            bpq_events_free(h);
        }

        /* 5) Match exacto por origin_id en BD + prioridad CSNMan + Mww + proyeccion */
        c2.group_max_solutions = 100;
        h = bpq_events_new(&c2);
        CK(h != NULL);
        if (h) {
            const BpqEvent *ev;
            char buf[64];
            BpqMagMsg m;

            make_sol(&s, 3000, 163, 1, 6, 0.3, 0, 'C');
            snprintf(s.origin_id, sizeof(s.origin_id), "E3000:163:1:I");
            CK(bpq_events_feed_arc_event(h, &s, 1700000001.0, "E3000") == 0);

            make_sol(&s, 3000, 163, 2, 8, 0.2, 1, 'C');
            s.confirmed = 1;
            snprintf(s.origin_id, sizeof(s.origin_id), "E3000:163:2");
            CK(bpq_events_feed_arc_event(h, &s, 1700000002.0, "E3000") == 0);

            memset(&m, 0, sizeof(m));
            m.qid = 3000; m.mod = 163; m.version = 1; m.has_version = 1;
            m.value = 4.0; m.nsta = 5;
            snprintf(m.type, sizeof(m.type), "ML");
            snprintf(m.algorithm, sizeof(m.algorithm), "CSNNet");
            CK(bpq_events_feed_origin_mag(h, "E3000", "E3000:163:1:I", &m) == 0);

            m.version = 2; m.value = 4.4; m.nsta = 7;
            snprintf(m.algorithm, sizeof(m.algorithm), "CSNMan");
            CK(bpq_events_feed_origin_mag(h, "E3000", "E3000:163:2", &m) == 0);
            /* Una automatica posterior NO debe pisar CSNMan en el mismo origen */
            m.value = 3.9; m.nsta = 3;
            snprintf(m.algorithm, sizeof(m.algorithm), "CSNNet");
            CK(bpq_events_feed_origin_mag(h, "E3000", "E3000:163:2", &m) == 0);

            /* Mww en slot 4 */
            m.value = 4.6; m.nsta = 6;
            snprintf(m.type, sizeof(m.type), "Mww");
            snprintf(m.algorithm, sizeof(m.algorithm), "WPhase");
            CK(bpq_events_feed_origin_mag(h, "E3000", "E3000:163:2", &m) == 0);

            ev = bpq_events_at(h, 0);
            bpq_origin_cell(ev, 0, 11, buf, sizeof(buf));
            ck_str(buf, "4.0-5", __LINE__);
            bpq_origin_cell(ev, 1, 11, buf, sizeof(buf));
            ck_str(buf, "4.4-7", __LINE__);
            bpq_event_mww(ev, 1, buf, sizeof(buf));
            ck_str(buf, "4.6-6", __LINE__);

            /* Nueva solucion preferida sin magnitud propia: maestra proyecta ev_mag */
            make_sol(&s, 3000, 163, 3, 9, 0.1, 1, 'C');
            s.confirmed = 1;
            snprintf(s.origin_id, sizeof(s.origin_id), "E3000:163:3");
            CK(bpq_events_feed_arc_event(h, &s, 1700000003.0, "E3000") == 0);
            ck_cell(ev, 8, "4.4-7", __LINE__);
            bpq_origin_cell(ev, 2, 11, buf, sizeof(buf));
            ck_str(buf, "-", __LINE__);
            bpq_events_free(h);
        }
    }

    /* --- 12. argumentos invalidos --- */
    CK(bpq_events_feed_arc(NULL, &s) == -1);
    CK(bpq_events_feed_arc(e, NULL) == -1);
    CK(bpq_events_feed_arc_at(NULL, &s, 1.0) == -1);
    CK(bpq_events_feed_arc_at(e, NULL, 1.0) == -1);
    CK(bpq_events_feed_arc_event(NULL, &s, 0.0, "x") == -1);
    CK(bpq_events_feed_arc_event(e, NULL, 0.0, "x") == -1);
    CK(bpq_events_feed_mag(NULL, &mag) == -1);
    CK(bpq_events_feed_mag(e, NULL) == -1);
    CK(bpq_events_feed_mag_event(NULL, &mag, "x") == -1);
    CK(bpq_events_feed_mag_event(e, NULL, "x") == -1);
    CK(bpq_events_reserve(NULL, 10) == -1);
    CK(bpq_events_reserve(e, 0) == -1);
    CK(bpq_events_at(e, -1) == NULL);
    CK(bpq_events_at(e, 99) == NULL);
    CK(bpq_event_nsols(NULL) == 0);
    CK(bpq_event_preferred(NULL) == -1);
    CK(isfinite(bpq_event_sort_num(NULL, 0)) == 0);

    bpq_events_free(e);
    printf("== events checks=%d fallas=%d ==\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
