/*
 * CA2 (Fase 1.1): la caja de refinamiento en PROFUNDIDAD debe desacoplarse del
 * paso horizontal. Con RefineDepthKm chico, z queda clavada cerca del nodo de
 * grilla; con RefineDepthKm ampliado, z alcanza la profundidad verdadera.
 *
 * Se genera un evento sintetico a 60 km (fuera de los nodos de una grilla de
 * paso grueso) y se refina el MISMO candidato (epicentro verdadero, z=0) con
 * dos configuraciones que solo difieren en RefineDepthKm.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "../csnloc.h"

#define KM_PER_DEG 111.195

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
                              else printf("ok  : %s\n", msg); } while (0)

static double geoc(double lat_geo)
{
    double l = lat_geo * 0.017453292519943;
    return atan(0.993277 * tan(l)) / 0.017453292519943;
}

static void make_picks(const StationList *st, TTModel *tt,
                       double tr_lat_g, double tr_lon, double tr_depth,
                       double t0, Pick *picks, int *npick)
{
    int i, n = 0;
    for (i = 0; i < st->n; i++) {
        double delta = TT_GreatCircleDeg(tr_lat_g, tr_lon,
                                         st->lat_geoc_sta[i], st->st[i].lon);
        double tp, ts;
        if (TTModel_Predict(tt, delta, tr_depth, CSLOC_PHASE_P, &tp, NULL) != 0)
            continue;
        memset(&picks[n], 0, sizeof(Pick));
        strncpy(picks[n].sta, st->st[i].sta, sizeof(picks[n].sta) - 1);
        strcpy(picks[n].net, "C"); strcpy(picks[n].chan, "BHZ");
        strcpy(picks[n].loc, "--");
        picks[n].phase = CSLOC_PHASE_P;
        strcpy(picks[n].phase_name, "P");
        picks[n].t_epoch = t0 + tp;
        picks[n].weight = 1;
        n++;
        if (delta < 10.0 &&
            TTModel_Predict(tt, delta, tr_depth, CSLOC_PHASE_S, &ts, NULL) == 0) {
            memset(&picks[n], 0, sizeof(Pick));
            strncpy(picks[n].sta, st->st[i].sta, sizeof(picks[n].sta) - 1);
            strcpy(picks[n].net, "C"); strcpy(picks[n].chan, "BHZ");
            strcpy(picks[n].loc, "--");
            picks[n].phase = CSLOC_PHASE_S;
            strcpy(picks[n].phase_name, "S");
            picks[n].t_epoch = t0 + ts;
            picks[n].weight = 1;
            n++;
        }
    }
    *npick = n;
}

int main(void)
{
    StationList   st;
    TTModel       tt;
    CSLocParams   cfg_small, cfg_big, cfg_fixed;
    Pick          picks[CSLOC_MAX_PICKS];
    HypoCandidate h_small, h_big, h_fixed;
    double tr_lat_geo = -23.5, tr_lon = -70.0, tr_depth = 60.0;
    double tr_lat_g, t0 = 1.8e9;
    int    npick = 0;

    if (Stations_Load("test/test_stations.txt", &st) != 0 &&
        Stations_Load("test_stations.txt", &st) != 0) {
        printf("FAIL: no se pudo cargar estaciones\n"); return 1;
    }
    if (TTModel_Init(&tt, ".", "iasp91", 0.0, 180.0, 0.5) != 0) {
        printf("FAIL: TTModel_Init\n"); return 1;
    }

    tr_lat_g = geoc(tr_lat_geo);
    make_picks(&st, &tt, tr_lat_g, tr_lon, tr_depth, t0, picks, &npick);
    CHECK(npick >= 5, "se generaron >=5 picks sinteticos");

    memset(&cfg_small, 0, sizeof(cfg_small));
    cfg_small.PhaseWeightP = 1.0; cfg_small.PhaseWeightS = 0.8;
    cfg_small.RefineIterations = 3; cfg_small.RefineNodeKm = 5.0;
    cfg_small.RefineDepthKm = 5.0;     /* semiancho vertical chico */
    cfg_big = cfg_small;
    cfg_big.RefineDepthKm = 40.0;      /* semiancho vertical ampliado */
    cfg_fixed = cfg_big;               /* caja amplia, pero z FIJA */
    cfg_fixed.FixedDepthOn = 1;
    cfg_fixed.FixedDepthKm = 60.0;

    /* Mismo candidato de partida: epicentro verdadero, z en un NODO (0). */
    memset(&h_small, 0, sizeof(h_small));
    h_small.lat = tr_lat_g; h_small.lon = tr_lon;
    h_small.depth_km = 0.0; h_small.t0 = t0;
    h_small.nphases = (npick < CSLOC_MAX_PHASES) ? npick : CSLOC_MAX_PHASES;
    {
        int i;
        for (i = 0; i < h_small.nphases; i++) h_small.phase_idx[i] = i;
    }
    h_big = h_small;

    h_fixed = h_small;
    h_fixed.depth_km = 0.0;            /* semilla en un nodo, muy lejos de la fija */

    RefineHypo(&h_small, &st, picks, &tt, &cfg_small);
    RefineHypo(&h_big, &st, picks, &tt, &cfg_big);
    RefineHypo(&h_fixed, &st, picks, &tt, &cfg_fixed);

    printf("nodo de partida z=0.0  verdad z=%.1f\n", tr_depth);
    printf("small: z=%.1f  escape=%.1f  lat=%.4f lon=%.4f\n",
           h_small.depth_km, h_small.depth_km, h_small.lat, h_small.lon);
    printf("big  : z=%.1f  escape=%.1f  lat=%.4f lon=%.4f\n",
           h_big.depth_km, h_big.depth_km, h_big.lat, h_big.lon);

    CHECK(h_small.depth_km <= 8.76, "caja chica NO escapa del nodo (<=8.75 km)");
    CHECK(h_big.depth_km > 8.75, "caja ampliada escapa del nodo (>8.75 km)");
    CHECK(h_big.depth_km > h_small.depth_km, "caja ampliada mueve z mas lejos");
    CHECK(fabs(h_big.lat - h_small.lat) < 0.1,
          "lat no cambia significativamente al ampliar la caja vertical");
    CHECK(fabs(h_big.lon - h_small.lon) < 0.1,
          "lon no cambia significativamente al ampliar la caja vertical");

    printf("fixed: z=%.3f (objetivo 60.0)\n", h_fixed.depth_km);
    CHECK(fabs(h_fixed.depth_km - 60.0) < 1e-6,
          "profundidad fija: z no se mueve aunque la caja sea amplia");
    CHECK(fabs(h_fixed.lat - tr_lat_g) < 0.1 && fabs(h_fixed.lon - tr_lon) < 0.1,
          "profundidad fija: lat/lon se siguen refinando");

    /* H-03: cuando el candidato apunta a picks desplazados en la ventana
       (picks[10..10+k-1], con picks[0..9] llenos de ruido viejo t0-95 s),
       RefineHypo debe usar exclusivamente h->phase_idx[] y alcanzar RMS~0. */
    {
        Pick noisy_win[CSLOC_MAX_PICKS];
        HypoCandidate h_off;
        int i, k = (npick < 8) ? npick : 8;
        for (i = 0; i < 10; i++) {
            noisy_win[i] = picks[i % npick];
            noisy_win[i].t_epoch = t0 - 95.0 - i * 1.7;
        }
        for (i = 0; i < k; i++) noisy_win[10 + i] = picks[i];

        memset(&h_off, 0, sizeof(h_off));
        h_off.lat = tr_lat_g + 0.04;
        h_off.lon = tr_lon - 0.04;
        h_off.depth_km = 55.0;
        h_off.t0 = t0 + 1.2;
        h_off.nphases = k;
        for (i = 0; i < k; i++) h_off.phase_idx[i] = 10 + i;

        RefineHypo(&h_off, &st, noisy_win, &tt, &cfg_big);
        CHECK(fabs(h_off.t0 - t0) < 0.25 && h_off.rms_sec < 0.2,
              "H-03: RefineHypo usa phase_idx[] e ignora ruido al inicio de window");
    }

    TTModel_Free(&tt);

    if (fails) { printf("\n%d FALLOS\n", fails); return 1; }
    printf("\nOK test_refine_depth\n");
    return 0;
}
