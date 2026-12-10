/*
 * test_nlloc_bridge.c - valida nlloc_location_to_arc (H-01 y H-03):
 *   1. Conserva todas las fases S (tanto P+S en la misma estacion con canales
 *      HHZ y HHE separados y cambio de minuto entre P y S, como estaciones con
 *      SOLO fase S sin P) junto con sus residuales.
 *   2. Preserva centesimas exactas cuando sec(otime) < 1.00 s (0.72 s).
 *   3. Descarta fases con flag_ignore != 0 y rechaza soluciones ABORTED/REJECTED.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "GridLib.h"
#include "phaseloclist.h"
#include "../nlloc_bridge.h"
#include "../../csnhypodbp/csnhypodbp_group.h"

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
                              else printf("ok  : %s\n", msg); } while (0)

static double mk_epoch(int y, int mo, int d, int h, int mi, double s)
{
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = y - 1900;
    t.tm_mon  = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min  = mi;
    return (double)timegm(&t) + s;
}

int main(void)
{
    CsnhypodbpSolution in_sol, out_sol;
    char arc_in[8192], arc_out[8192];
    HypoDesc hypo;
    ArrivalDesc arr[5];
    Location loc;
    int len;

    /* 1) Construir un ARC de entrada con:
          - BO03 P (C1 HHZ --) y BO03 S (C1 HHE --) en minutos distintos
          - PB01 S (CX HHN 00) SIN fase P en PB01
          - MNMC P (C1 HHZ --) */
    memset(&in_sol, 0, sizeof(in_sol));
    in_sol.qid   = 202612;
    in_sol.otime = mk_epoch(2026, 10, 29, 17, 0, 0.50);
    in_sol.lat   = -22.0;
    in_sol.lon   = -68.8;
    in_sol.depth = 110.0;
    in_sol.nph   = 4;
    in_sol.npicks = 4;

    snprintf(in_sol.picks[0].sta,  sizeof(in_sol.picks[0].sta),  "BO03");
    snprintf(in_sol.picks[0].net,  sizeof(in_sol.picks[0].net),  "C1");
    snprintf(in_sol.picks[0].chan, sizeof(in_sol.picks[0].chan), "HHZ");
    in_sol.picks[0].phase  = 'P';
    in_sol.picks[0].t_pick = mk_epoch(2026, 10, 29, 17, 0, 55.10);

    snprintf(in_sol.picks[1].sta,  sizeof(in_sol.picks[1].sta),  "BO03");
    snprintf(in_sol.picks[1].net,  sizeof(in_sol.picks[1].net),  "C1");
    snprintf(in_sol.picks[1].chan, sizeof(in_sol.picks[1].chan), "HHE");
    in_sol.picks[1].phase  = 'S';
    in_sol.picks[1].t_pick = mk_epoch(2026, 10, 29, 17, 1, 14.85);

    snprintf(in_sol.picks[2].sta,  sizeof(in_sol.picks[2].sta),  "PB01");
    snprintf(in_sol.picks[2].net,  sizeof(in_sol.picks[2].net),  "CX");
    snprintf(in_sol.picks[2].chan, sizeof(in_sol.picks[2].chan), "HHN");
    snprintf(in_sol.picks[2].loc,  sizeof(in_sol.picks[2].loc),  "00");
    in_sol.picks[2].phase  = 'S';
    in_sol.picks[2].t_pick = mk_epoch(2026, 10, 29, 17, 1, 22.40);

    snprintf(in_sol.picks[3].sta,  sizeof(in_sol.picks[3].sta),  "MNMC");
    snprintf(in_sol.picks[3].net,  sizeof(in_sol.picks[3].net),  "C1");
    snprintf(in_sol.picks[3].chan, sizeof(in_sol.picks[3].chan), "HHZ");
    in_sol.picks[3].phase  = 'P';
    in_sol.picks[3].t_pick = mk_epoch(2026, 10, 29, 17, 0, 59.05);

    CHECK(csnhypodbp_arc_build(&in_sol, 0, arc_in, sizeof(arc_in)) == 0,
          "ARC de entrada con P+S y S huerfana construido");

    /* 2) Poblar Location de NLLoc (ordenando incluso S antes que P en BO03
          para simular el desempate arbitrario de qsort por distancia). */
    memset(&hypo, 0, sizeof(hypo));
    hypo.year      = 2026;
    hypo.month     = 10;
    hypo.day       = 29;
    hypo.hour      = 17;
    hypo.min       = 0;
    hypo.sec       = 0.72; /* < 1.00 s: antes NLLoc escribia "  72" -> 7.00 s */
    hypo.dlat      = -21.9985;
    hypo.dlong     = -68.7977;
    hypo.depth     = 115.36;
    hypo.nreadings = 4;
    hypo.gap       = 142.0;
    hypo.rms       = 0.18;
    snprintf(hypo.locStat, sizeof(hypo.locStat), "LOCATED");

    memset(arr, 0, sizeof(arr));
    /* Arrival 0: BO03 S ANTES de BO03 P */
    snprintf(arr[0].label, sizeof(arr[0].label), "BO03");
    snprintf(arr[0].phase, sizeof(arr[0].phase), "S");
    arr[0].year = 2026; arr[0].month = 10; arr[0].day = 29;
    arr[0].hour = 17;   arr[0].min   = 1;  arr[0].sec = 14.85;
    arr[0].residual = 0.34; arr[0].weight = 0.85;

    /* Arrival 1: BO03 P */
    snprintf(arr[1].label, sizeof(arr[1].label), "BO03");
    snprintf(arr[1].phase, sizeof(arr[1].phase), "P");
    arr[1].year = 2026; arr[1].month = 10; arr[1].day = 29;
    arr[1].hour = 17;   arr[1].min   = 0;  arr[1].sec = 55.10;
    arr[1].residual = -0.12; arr[1].weight = 1.10;

    /* Arrival 2: PB01 S (sin P en PB01) */
    snprintf(arr[2].label, sizeof(arr[2].label), "PB01");
    snprintf(arr[2].phase, sizeof(arr[2].phase), "S");
    arr[2].year = 2026; arr[2].month = 10; arr[2].day = 29;
    arr[2].hour = 17;   arr[2].min   = 1;  arr[2].sec = 22.40;
    arr[2].residual = -0.45; arr[2].weight = 0.90;

    /* Arrival 3: MNMC P */
    snprintf(arr[3].label, sizeof(arr[3].label), "MNMC");
    snprintf(arr[3].phase, sizeof(arr[3].phase), "P");
    arr[3].year = 2026; arr[3].month = 10; arr[3].day = 29;
    arr[3].hour = 17;   arr[3].min   = 0;  arr[3].sec = 59.05;
    arr[3].residual = 0.08; arr[3].weight = 1.05;

    /* Arrival 4: estacion ignorada sin grilla */
    snprintf(arr[4].label, sizeof(arr[4].label), "NOGRD");
    snprintf(arr[4].phase, sizeof(arr[4].phase), "P");
    arr[4].year = 2026; arr[4].month = 10; arr[4].day = 29;
    arr[4].hour = 17;   arr[4].min   = 1;  arr[4].sec = 5.00;
    arr[4].flag_ignore = 1; arr[4].weight = 0.0;

    memset(&loc, 0, sizeof(loc));
    loc.phypo     = &hypo;
    loc.parrivals = arr;
    loc.narrivals = 5;

    len = nlloc_location_to_arc(&loc, arc_in, (int)strlen(arc_in),
                                arc_out, sizeof(arc_out));
    CHECK(len > 0, "nlloc_location_to_arc genera ARC valido");
    CHECK(csnhypodbp_parse_solution(arc_out, (size_t)len, 164, &out_sol) == 0,
          "ARC de nlloc_bridge parseable por csnhypodbp_parse_solution");

    CHECK(fabs(out_sol.otime - mk_epoch(2026, 10, 29, 17, 0, 0.72)) < 0.005,
          "H-03: otime con sec=0.72 (<1 s) preserva 0.72 exacto (no 7.00 s)");
    CHECK(out_sol.npicks == 4,
          "H-01: conserva las 4 fases activas (2 P + 2 S) y omite flag_ignore");

    /* Arrival 0: BO03 S */
    CHECK(strcmp(out_sol.picks[0].sta, "BO03") == 0 &&
          out_sol.picks[0].phase == 'S' &&
          strcmp(out_sol.picks[0].chan, "HHE") == 0 &&
          fabs(out_sol.picks[0].t_pick - mk_epoch(2026, 10, 29, 17, 1, 14.85)) < 0.005 &&
          fabs(out_sol.picks[0].residual - 0.34) < 0.005,
          "H-01: BO03 S conserva canal HHE, minuto siguiente y residual +0.34");

    /* Arrival 1: BO03 P */
    CHECK(strcmp(out_sol.picks[1].sta, "BO03") == 0 &&
          out_sol.picks[1].phase == 'P' &&
          strcmp(out_sol.picks[1].chan, "HHZ") == 0 &&
          fabs(out_sol.picks[1].residual - (-0.12)) < 0.005,
          "H-01: BO03 P conserva canal HHZ y residual -0.12");

    /* Arrival 2: PB01 S huerfana */
    CHECK(strcmp(out_sol.picks[2].sta, "PB01") == 0 &&
          out_sol.picks[2].phase == 'S' &&
          strcmp(out_sol.picks[2].net, "CX") == 0 &&
          strcmp(out_sol.picks[2].chan, "HHN") == 0 &&
          strcmp(out_sol.picks[2].loc, "00") == 0 &&
          fabs(out_sol.picks[2].residual - (-0.45)) < 0.005,
          "H-01: PB01 S huerfana (sin P) sobrevive con CX.PB01.00.HHN y residual -0.45");

    /* 3) Soluciones ABORTED / REJECTED se rechazan con -2 */
    snprintf(hypo.locStat, sizeof(hypo.locStat), "ABORTED");
    CHECK(nlloc_location_to_arc(&loc, arc_in, (int)strlen(arc_in),
                                arc_out, sizeof(arc_out)) == -2,
          "H-01: locStat=ABORTED devuelve -2");
    snprintf(hypo.locStat, sizeof(hypo.locStat), "REJECTED");
    CHECK(nlloc_location_to_arc(&loc, arc_in, (int)strlen(arc_in),
                                arc_out, sizeof(arc_out)) == -2,
          "H-01: locStat=REJECTED devuelve -2");

    if (fails) { printf("\n%d FALLOS\n", fails); return 1; }
    printf("\nOK test_nlloc_bridge\n");
    return 0;
}
