/*
 * CA2: carga del conjunto de grillas anidadas y precómputo de estaciones.
 *   - dos grillas con niveles distintos -> gs.n==2 con niveles correctos.
 *   - sin grillas configuradas -> error.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../csnloc.h"

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
                              else printf("ok  : %s\n", msg); } while (0)

static void write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror("fopen"); return; }
    fputs(content, f);
    fclose(f);
}

int main(void)
{
    StationList  st;
    CSLocParams  cfg;
    GridSet      gs;
    int          rc;

    if (Stations_Load("test/test_stations.txt", &st) != 0 &&
        Stations_Load("test_stations.txt", &st) != 0) {
        printf("FAIL: no se pudo cargar estaciones\n"); return 1;
    }

    write_file("/tmp/csnloc_gs_global.grid",
        "Name Global\nLatMin -60\nLatMax 10\nLonMin -100\nLonMax -30\n"
        "NodeKm 50\nDepthLayers 10,50,100,300\nStaMaxDistKm 1200\n"
        "NumStationsPerNode 20\nMaxNodes 2000000\n");
    write_file("/tmp/csnloc_gs_local.grid",
        "Name Centro\nLatMin -36\nLatMax -30\nLonMin -74\nLonMax -68\n"
        "NodeKm 10\nDepthLayers 5,10,20,40,80,160,300\nStaMaxDistKm 800\n"
        "NumStationsPerNode 20\nMaxNodes 200000\n");

    memset(&cfg, 0, sizeof(cfg));
    cfg.GridActivationMinPicks = 3;
    cfg.GridActivationMarginDeg = 1.0;
    snprintf(cfg.GridFiles[0], CSLOC_STR, "/tmp/csnloc_gs_global.grid");
    cfg.GridFileLevel[0] = GRID_LEVEL_GLOBAL;
    snprintf(cfg.GridFiles[1], CSLOC_STR, "/tmp/csnloc_gs_local.grid");
    cfg.GridFileLevel[1] = GRID_LEVEL_LOCAL;
    cfg.n_gridfiles = 2;

    rc = GridSet_Load(&gs, &cfg, &st);
    CHECK(rc == 0, "CA2: GridSet_Load ok");
    CHECK(gs.n == 2, "CA2: dos grillas cargadas");
    CHECK(gs.g[0].level == GRID_LEVEL_GLOBAL, "CA2: nivel global");
    CHECK(gs.g[1].level == GRID_LEVEL_LOCAL, "CA2: nivel local");
    CHECK(gs.g[0].n_nodes > 0 && gs.g[1].n_nodes > 0, "CA2: nodos construidos");
    CHECK(gs.g[1].nnz > 0, "CA2: precómputo con estaciones asociadas");
    CHECK(gs.g[1].sta_mask != NULL && gs.g[1].n_sta == st.n,
          "CA2: mascara de estaciones");
    GridSet_Free(&gs);

    /* Profundidad fija: TODAS las grillas quedan con un solo nodo z, y el
       precomputo de estaciones se hace sobre ese eje. */
    cfg.FixedDepthOn = 1;
    cfg.FixedDepthKm = 33.0;
    rc = GridSet_Load(&gs, &cfg, &st);
    CHECK(rc == 0, "CA2: GridSet_Load con profundidad fija");
    CHECK(gs.n == 2, "CA2: dos grillas con profundidad fija");
    CHECK(gs.g[0].nz == 1 && gs.g[1].nz == 1, "CA2: nz==1 en ambas");
    CHECK(fabs(gs.g[0].depth[0] - 33.0) < 1e-9 &&
          fabs(gs.g[1].depth[0] - 33.0) < 1e-9, "CA2: z == 33 en ambas");
    CHECK(gs.g[0].n_nodes == gs.g[0].nx * gs.g[0].ny &&
          gs.g[0].node_sta_off != NULL, "CA2: CSR sobre el eje fijo");
    GridSet_Free(&gs);

    /* Orden invertido en .d (Local antes que Global) -> GridSet_Load ordena
       establemente de gruesa a fina y precomputa E-W en latitud austral. */
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.GridFiles[0], CSLOC_STR, "/tmp/csnloc_gs_local.grid");
    cfg.GridFileLevel[0] = GRID_LEVEL_LOCAL;
    snprintf(cfg.GridFiles[1], CSLOC_STR, "/tmp/csnloc_gs_global.grid");
    cfg.GridFileLevel[1] = GRID_LEVEL_GLOBAL;
    cfg.n_gridfiles = 2;
    rc = GridSet_Load(&gs, &cfg, &st);
    CHECK(rc == 0 && gs.g[0].level == GRID_LEVEL_GLOBAL &&
          gs.g[1].level == GRID_LEVEL_LOCAL,
          "GridSet_Load ordena GLOBAL antes que LOCAL aunque .d invierta");
    GridSet_Free(&gs);

    {
        /* Estacion al Este en latitud -53 grados (~735 km < 800 km, pero
           dlon=11 grados > 800/111.195 = 7.19 grados): debe entrar al CSR. */
        StationList st_south;
        Grid g_south;
        memset(&st_south, 0, sizeof(st_south));
        strcpy(st_south.st[0].sta, "MAG1");
        st_south.st[0].lat = -53.0;
        st_south.st[0].lon = -60.0;
        st_south.lat_geoc_sta[0] = atan(0.993277 * tan(-53.0 * 0.017453292519943))
                                   / 0.017453292519943;
        st_south.n = 1;
        write_file("/tmp/csnloc_gs_south.grid",
            "Name Magallanes\nLatMin -53.5\nLatMax -52.5\nLonMin -71.5\nLonMax -70.5\n"
            "NodeKm 50\nDepthLayers 10\nStaMaxDistKm 800\nNumStationsPerNode 10\n");
        rc = Grid_LoadFile("/tmp/csnloc_gs_south.grid", GRID_LEVEL_LOCAL, &g_south);
        CHECK(rc == 0 && Grid_PrecomputeStations(&g_south, &st_south) == 0 &&
              g_south.nnz > 0 && g_south.sta_mask[0] == 1,
              "CSR austral no recorta estacion E-W dentro de StaMaxDistKm");
        Grid_Free(&g_south);
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.n_gridfiles = 0;
    rc = GridSet_Load(&gs, &cfg, &st);
    CHECK(rc == -1, "CA2: sin grillas configuradas falla");

    if (fails) { printf("\n%d FALLOS\n", fails); return 1; }
    printf("\nOK test_gridset_load\n");
    return 0;
}
