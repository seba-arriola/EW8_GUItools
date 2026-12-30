/******************************************************************************
 * nlloc_ring.c                                                               *
 *                                                                            *
 * Modulo EarthWorm de ANILLO que refina hipocentros con NonLinLoc (NLLoc).   *
 *                                                                            *
 * Igual que hyp2000_ring: lee los ARC de csnloc (HYPO_RING), convierte las   *
 * fases a observaciones NLLOC_OBS, llama a NLLoc() ENLAZADO como libreria,   *
 * y escribe el ARC refinado en otro anillo. NO usa la cadena sausage.        *
 *                                                                            *
 *   InRing (TYPE_HYP2000ARC) -> obs NLLOC -> NLLoc() -> OutRing (ARC)        *
 *                                                                            *
 * El control de NLLoc es un fichero plantilla (ControlFile); el modulo solo  *
 * reemplaza la linea LOCFILES (obs + ttimeRoot + outRoot). NLLoc escribe el  *
 * ARC Y2K en <outRoot>.sum.grid0.loc.arc (LOCHYPOUT SAVE_HYPOINVERSE_Y2000_ARC*
 * en la plantilla).                                                          *
 ******************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <stdint.h>
#include <sys/wait.h>
#include <errno.h>
#include <sys/stat.h>

#include "kom.h"
#include "earthworm.h"
#include "transport.h"
#include "../csnhypodbp/csnhypodbp_locator.h"
#include "../csnloc/live_assoc.h"
#include "../csnloc/live_refine.h"

#include "nlloc_depth.h"
#include "nlloc_bridge.h"
#include <ewgui/arc_layout.h>

#ifndef INST_WILDCARD
#define INST_WILDCARD 0
#endif
#ifndef MOD_WILDCARD
#define MOD_WILDCARD 0
#endif

#define MAX_STR  256
#define MAX_ARC  65536
#define MAX_MSG  MAX_ARC
#define MAX_OBS  (256 * 1024)

#ifndef RAD
#define RAD 0.017453292519943
#endif

static char  MyModName[MAX_STR]   = "MOD_NLLOC_RING";
static char  InRingName[MAX_STR]  = "HYPO_RING";
static char  OutRingName[MAX_STR] = "HYPO_RING_REF";   /* REF2 = confirmaciones de la GUI */
static char  ControlFile[MAX_STR] = "";
static char  TtimeRoot[MAX_STR]   = "";
static char  OutRoot[MAX_STR]     = "";
static char  WorkDir[MAX_STR]     = "";
static char  GridFile[MAX_STR]    = "";
static char  SourceCode[2]        = "W";
static int   HeartbeatInt = 30;
static int   LogFile      = 1;
static int   Debug        = 0;
static int   MinPhases    = 0;
static double MaxRMS      = 0.0;
static double MaxGapDeg   = 300.0;   /* 0 = sin filtro */
/* Profundidad fija (NLLoc no la soporta nativa): ventana z de 2 nodos. */
static double FixedDepthKm     = -1.0;   /* <0 = busqueda libre */
static double FixDepthSpacingKm = 0.1;   /* km entre los 2 nodos z */
static int   LiveUsage      = 0;     /* de csnhypodbpqt.d */
static int   LiveRecalcSec  = 90;    /* time_recalc_live de la tabla */
static int   LiveNRetry     = 2;     /* N_retry de la tabla */
static char  InPickRingName[MAX_STR] = "PICK_RING";
static char  ConfRingName[MAX_STR]   = "HYPO_RING_REF2";
static char  StaFile[MAX_STR]        = "estaciones_107.txt";
static char  TauModel[MAX_STR]       = "iasp91";
static double LivePickLookbackSec  = 300.0;
static double LivePickResidualSecP = 3.0;
static double LivePickResidualSecS = 5.0;
static int    LiveMaxIter          = 3;
static double LiveEventTTLSec      = 600.0;
static int    EngineTimeoutSec     = 120;
static double ObsSigmaP            = 0.10;
static double ObsSigmaS            = 0.20;
static int    g_offline_mode       = 0;
static int    g_offline_stdin      = 0;
static time_t g_last_beat          = 0;
static long   g_last_dt_ms         = 0;
static StationList LiveStations;
static TTModel     LiveTT;
static int         LiveTTReady = 0;
static LiveRefine *g_live = NULL;

/* Volumen de busqueda: si la plantilla lo deja pequeno/fijo, NLLoc devuelve la
   solucion pegada al borde. Estas claves reescriben TRANS y LOCGRID. */
static int    HaveTrans   = 0;
static double TransLat    = 0.0, TransLon = 0.0;
static int    HaveLocGrid = 0;
static int    LG_nx = 0, LG_ny = 0, LG_nz = 0;
static double LG_x0 = 0.0, LG_y0 = 0.0, LG_z0 = 0.0;
static double LG_dx = 0.0, LG_dy = 0.0, LG_dz = 0.0;
/* Si > 0, re-centra el LOCGRID de la banda elegida en el EPICENTRO DE ENTRADA
   con este lado (km), recortado al alcance del modelo. NLLoc no acepta
   hipocentro semilla, asi que el volumen de busqueda es la unica forma de
   decirle donde mirar: con un LOCGRID fijo la solucion se pega al borde, y con
   uno gigante (p.ej. el modelo fusionado de todo Chile, 409x945x80) el octree
   NO converge. 0 = usar el LOCGRID de la plantilla tal cual. */
static double LocGridKm = 0.0;

/* Si no esta vacio, reemplaza la linea LOCSEARCH de la plantilla. Formato:
 * "OCT nx ny nz min_node max_nodes scatter density stop". La busqueda por
 * defecto de las bandas 3D (96x48x6, min 0.05 km, stop=0) tarda minutos por
 * fase; esta clave permite bajarla sin tocar /mnt/d. */
static char   LocSearch[MAX_STR] = "";

/* Bandas de modelo 3D: cada una aporta su TtimeRoot y ControlFile. Las bandas
   se solapan (~4 grados), asi que entre las que contienen el hipocentro gana
   la que cubre MAS estaciones del evento (ver select_model). */
#define MAX_BANDS 16
#define MAX_STA   256
typedef struct {
    char   name[MAX_STR];
    double latmin, latmax, lonmin, lonmax;
    char   ttroot[MAX_STR];
    char   ctl[MAX_STR];
} MODEL_BAND;
static MODEL_BAND bands[MAX_BANDS];
static int        nbands = 0;
static char       FallbackTtRoot[MAX_STR] = "";
static char       FallbackCtl[MAX_STR]    = "";
/* TransOrigin/LocGrid son globales: solo se aplican si el modelo elegido NO es
   una banda (si lo fueran, pisarian el TRANS/LOCGRID propio de la banda). */
static int        g_use_global_grid = 1;
static char       g_sel_model[MAX_STR] = "";  /* banda/modelo -> velocity_model */

static SHM_INFO      InRegion, OutRegion, PickRegion, ConfRegion;
static long          InKey = -1, OutKey = -1, PickKey = -1, ConfKey = -1;
static int           PickAttached = 0, ConfAttached = 0;
static unsigned char MyInstId, MyModId;
static unsigned char TypeHyp2000Arc, TypeHeartbeat, TypeError, TypePickSCNL;

static int    HaveGrid = 0;
static double GLatMin, GLatMax, GLonMin, GLonMax;

/* ------------------------------------------------------------------------- */
/* Configuracion                                                             */
/* ------------------------------------------------------------------------- */
static int read_config(const char *file)
{
    char *com, *str;

    if (!k_open(file)) { fprintf(stderr, "nlloc_ring: no se pudo abrir %s\n", file); return -1; }
    while (k_rd()) {
        com = k_str();
        if (!com || com[0] == '#') continue;
        if      (k_its("MyModuleId"))   { str = k_str(); if (str) strncpy(MyModName, str, sizeof(MyModName)-1); }
        else if (k_its("InRing"))       { str = k_str(); if (str) strncpy(InRingName, str, sizeof(InRingName)-1); }
        else if (k_its("OutRing"))      { str = k_str(); if (str) strncpy(OutRingName, str, sizeof(OutRingName)-1); }
        else if (k_its("HeartBeatInt")) HeartbeatInt = k_int();
        else if (k_its("LogFile"))      LogFile = k_int();
        else if (k_its("Debug"))        Debug = k_int();
        else if (k_its("SourceCode"))   { str = k_str(); if (str) SourceCode[0] = str[0]; }
        else if (k_its("ControlFile"))  { str = k_str(); if (str) strncpy(ControlFile, str, sizeof(ControlFile)-1); }
        else if (k_its("TtimeRoot"))    { str = k_str(); if (str) strncpy(TtimeRoot, str, sizeof(TtimeRoot)-1); }
        else if (k_its("OutRoot"))      { str = k_str(); if (str) strncpy(OutRoot, str, sizeof(OutRoot)-1); }
        else if (k_its("WorkDir"))      { str = k_str(); if (str) strncpy(WorkDir, str, sizeof(WorkDir)-1); }
        else if (k_its("GridFile"))     { str = k_str(); if (str) strncpy(GridFile, str, sizeof(GridFile)-1); }
        else if (k_its("MinPhases"))    MinPhases = k_int();
        else if (k_its("MaxRMS"))       MaxRMS = k_val();
        else if (k_its("MaxGapDeg"))    MaxGapDeg = k_val();
        else if (k_its("FixedDepthKm")) FixedDepthKm = k_val();
        else if (k_its("FixDepthSpacingKm")) FixDepthSpacingKm = k_val();
        else if (k_its("InPickRing"))   { str = k_str(); if (str) strncpy(InPickRingName, str, sizeof(InPickRingName)-1); }
        else if (k_its("ConfRing"))     { str = k_str(); if (str) strncpy(ConfRingName, str, sizeof(ConfRingName)-1); }
        else if (k_its("StaFile"))      { str = k_str(); if (str) strncpy(StaFile, str, sizeof(StaFile)-1); }
        else if (k_its("TauTable"))     { str = k_str(); if (str) {
                                            char t[MAX_STR];
                                            snprintf(t, sizeof(t), "%s", str);
                                            if (strstr(t, ".tbl")) *strstr(t, ".tbl") = '\0';
                                            strncpy(TauModel, t, sizeof(TauModel)-1);
                                          } }
        else if (k_its("LivePickLookbackSec"))  LivePickLookbackSec = k_val();
        else if (k_its("LivePickResidualSecP")) LivePickResidualSecP = k_val();
        else if (k_its("LivePickResidualSecS")) LivePickResidualSecS = k_val();
        else if (k_its("LiveMaxIter"))          LiveMaxIter = k_int();
        else if (k_its("LiveEventTTLSec"))      LiveEventTTLSec = k_val();
        else if (k_its("EngineTimeoutSec"))     EngineTimeoutSec = k_int();
        else if (k_its("ObsSigmaP"))            ObsSigmaP = k_val();
        else if (k_its("ObsSigmaS"))            ObsSigmaS = k_val();
        else if (k_its("LocGridKm"))      LocGridKm = k_val();
        else if (k_its("LocSearch")) {
            char   kind[16] = "";
            int    nx, ny, nz, maxn, nsc, dens, stop;
            double minn;

            str = k_str();
            if (str) snprintf(kind, sizeof(kind), "%s", str);
            nx = k_int();
            ny = k_int();
            nz = k_int();
            minn = k_val();
            maxn = k_int();
            nsc = k_int();
            dens = k_int();
            stop = k_int();
            if (strcmp(kind, "OCT") != 0 || nx <= 0 || ny <= 0 || nz <= 0 ||
                !(minn > 0.0) || maxn <= 0 || nsc < 0 || dens < 0 || dens > 4 ||
                (stop != 0 && stop != 1)) {
                fprintf(stderr,
                        "nlloc_ring: LocSearch invalido; formato "
                        "LocSearch OCT nx ny nz min_node max_nodes scatter "
                        "density stop\n");
                k_close();
                return -1;
            }
            snprintf(LocSearch, sizeof(LocSearch),
                     "%s %d %d %d %.6g %d %d %d %d",
                     kind, nx, ny, nz, minn, maxn, nsc, dens, stop);
        }
        else if (k_its("TransOrigin")) {
            str = k_str();
            if (str) { TransLat = atof(str); TransLon = k_val(); HaveTrans = 1; }
        }
        else if (k_its("LocGrid")) {
            LG_nx = k_int(); LG_ny = k_int(); LG_nz = k_int();
            LG_x0 = k_val(); LG_y0 = k_val(); LG_z0 = k_val();
            LG_dx = k_val(); LG_dy = k_val(); LG_dz = k_val();
            HaveLocGrid = 1;
        }
        else if (k_its("ModelBand")) {
            if (nbands >= MAX_BANDS) {
                fprintf(stderr, "nlloc_ring: demasiadas ModelBand (max %d)\n", MAX_BANDS);
                k_close(); return -1;
            }
            str = k_str();
            if (str) strncpy(bands[nbands].name, str, sizeof(bands[nbands].name)-1);
            bands[nbands].latmin = k_val(); bands[nbands].latmax = k_val();
            bands[nbands].lonmin = k_val(); bands[nbands].lonmax = k_val();
            str = k_str();
            if (str) strncpy(bands[nbands].ttroot, str, sizeof(bands[nbands].ttroot)-1);
            str = k_str();
            if (str) strncpy(bands[nbands].ctl, str, sizeof(bands[nbands].ctl)-1);
            nbands++;
        }
        else if (k_its("ModelFallback")) {
            str = k_str();
            if (str) strncpy(FallbackTtRoot, str, sizeof(FallbackTtRoot)-1);
            str = k_str();
            if (str) strncpy(FallbackCtl, str, sizeof(FallbackCtl)-1);
        }
        else continue;
        if (k_err()) { fprintf(stderr, "nlloc_ring: error de config en '%s'\n", com); k_close(); return -1; }
    }
    k_close();
    return 0;
}

static int load_grid_bbox(const char *path)
{
    FILE *fp = fopen(path, "r");
    char  line[512];
    int   got = 0;
    /* El modulo hace chdir(WorkDir): si GridFile es relativo, resolverlo
       contra EW_PARAMS (donde vive el .grid de csnloc). */
    if (!fp && path[0] != '/') {
        const char *ep = getenv("EW_PARAMS");
        if (ep && ep[0]) {
            char full[MAX_STR];
            snprintf(full, sizeof(full), "%s/%s", ep, path);
            fp = fopen(full, "r");
            if (fp) logit("t", "nlloc_ring: GridFile resuelto contra EW_PARAMS: %s\n", full);
        }
    }
    if (!fp) { logit("et", "nlloc_ring: no se pudo abrir GridFile <%s>\n", path); return -1; }
    while (fgets(line, sizeof(line), fp)) {
        char *h = strchr(line, '#'); if (h) *h = '\0';
        if      (sscanf(line, "LatMin %lf", &GLatMin) == 1) got |= 1;
        else if (sscanf(line, "LatMax %lf", &GLatMax) == 1) got |= 2;
        else if (sscanf(line, "LonMin %lf", &GLonMin) == 1) got |= 4;
        else if (sscanf(line, "LonMax %lf", &GLonMax) == 1) got |= 8;
    }
    fclose(fp);
    if (got != 15) { logit("et", "nlloc_ring: GridFile sin bbox completo\n"); return -1; }
    HaveGrid = 1;
    logit("t", "nlloc_ring: region lat[%.3f..%.3f] lon[%.3f..%.3f]\n",
          GLatMin, GLatMax, GLonMin, GLonMax);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* ARC -> observaciones NLLOC_OBS                                            */
/* ------------------------------------------------------------------------- */
static int arc_header(const char *msg, int len,
                      double *lat, double *lon, double *z,
                      int *nph, double *rms, double *gap)
{
    char b[8];
    if (len < 52) return -1;
    if (lat) {
        double d, m; char dir;
        b[0]=msg[16]; b[1]=msg[17]; b[2]=0; d=atof(b); dir=msg[18];
        b[0]=msg[19]; b[1]=msg[20]; b[2]=msg[21]; b[3]=msg[22]; b[4]=0; m=atof(b)/100.0;
        *lat = d + m/60.0; if (dir=='S') *lat = -*lat;
    }
    if (lon) {
        double d, m; char dir;
        b[0]=msg[23]; b[1]=msg[24]; b[2]=msg[25]; b[3]=0; d=atof(b); dir=msg[26];
        b[0]=msg[27]; b[1]=msg[28]; b[2]=msg[29]; b[3]=msg[30]; b[4]=0; m=atof(b)/100.0;
        *lon = d + m/60.0; if (dir=='W') *lon = -*lon;
    }
    if (z)   { b[0]=msg[31]; b[1]=msg[32]; b[2]=msg[33]; b[3]=msg[34]; b[4]=msg[35]; b[5]=0; *z=atof(b)/100.0; }
    if (nph) { b[0]=msg[39]; b[1]=msg[40]; b[2]=msg[41]; b[3]=0; *nph=atoi(b); }
    if (gap) { b[0]=msg[42]; b[1]=msg[43]; b[2]=msg[44]; b[3]=0; *gap=atof(b); }
    if (rms) { b[0]=msg[48]; b[1]=msg[49]; b[2]=msg[50]; b[3]=msg[51]; b[4]=0; *rms=atof(b)/100.0; }
    return 0;
}

/* qid (offset 136,10) y version (offset 178,4 con fallback 161,1) del ARC. */
static void arc_parse_id(const char *arc, int len,
                         char *qid, size_t qsz, char *ver, size_t vsz)
{
    if (qsz) {
        size_t n = (qsz - 1 < 10) ? qsz - 1 : 10;
        if (len >= (int)(136 + n)) {
            size_t i;
            memcpy(qid, arc + 136, n); qid[n] = '\0';
            for (i = n; i > 0 && qid[i-1] == ' '; i--) qid[i-1] = '\0';
        } else qid[0] = '\0';
    }
    if (vsz >= 2) {
        if (len >= 182) {
            size_t i;
            memcpy(ver, arc + 178, 4); ver[4] = '\0';
            for (i = 4; i > 0 && ver[i-1] == ' '; i--) ver[i-1] = '\0';
            if (ver[0] == '\0' && len >= 162) { ver[0] = arc[161]; ver[1] = '\0'; }
        } else if (len >= 162) { ver[0] = arc[161]; ver[1] = '\0'; }
        else ver[0] = '\0';
    }
}

/* Busca en el ARC de ENTRADA la linea de fase de (sta, phase) y copia sus
   columnas de SCNL. NLLoc escribe la RED en blanco y arma el canal como
   comp(1 letra)+inst(3) tomados del OBS, asi que su ARC de salida salia SIN red
   y SIN canal; csnhypodbp y HYPOINVERSE emparejan las fases por
   STA+NET+COMP3+LOC (LET 5 2 3 0 0) y con "--"/blancos rechazan TODAS las
   fases. Devuelve 1 si encontro la fase de entrada. */
static int arc_in_scl(const char *in, int in_len, const char *sta, char phase,
                      char *net, char *chan, char *loc)
{
    const char *p = in, *end = in + in_len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        int l = nl ? (int)(nl - p) : (int)(end - p);
        if (l >= 114 && p[0] != '$' && p[14] == phase &&
            strncmp(p, sta, 5) == 0) {
            memcpy(net,  p + 5,   2); net[2]  = '\0';
            memcpy(chan, p + 9,   3); chan[3] = '\0';
            memcpy(loc,  p + 111, 2); loc[2]  = '\0';
            return 1;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

/* Reescribe el ARC de salida de NLLoc: copia qid/version del ARC de csnloc
   (para que csnhypodbp agrupe el refinado con el evento) y lo emite con el
   layout canonico: L1 197, L2 "$1" 197, y por fase 114 + continuacion 114
   ("$1" en 104-105), cerrado por el terminador. Las lineas "$" del ARC del
   motor no son fases. Devuelve la nueva longitud. */
static int arc_rewrite_id(char *arc, int len, const char *arc_in, int in_len)
{
    static char tmp[MAX_ARC];
    int tlen = 0, first = 1;
    const char *p = arc, *end = arc + len;
    char qid[11], v178[5] = "0000";
    char v161 = '0';
    char manual = EWGUI_ARC_AUTO_CHAR;

    if (in_len >= 146) memcpy(qid, arc_in + 136, 10);
    else               memset(qid, ' ', 10);
    qid[10] = '\0';
    if (in_len >= 162) v161 = arc_in[161];
    if (in_len >= 182) { memcpy(v178, arc_in + 178, 4); v178[4] = '\0'; }
    if (in_len >= EWGUI_ARC_MANUAL_OFF + 1) manual = arc_in[EWGUI_ARC_MANUAL_OFF];

    while (p < end && tlen + 2 * 115 + 116 < MAX_ARC) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        int l = nl ? (int)(nl - p) : (int)(end - p);
        char line[200];

        if (l > 0 && p[l-1] == '\r') l--;
        if (l <= 0) { if (nl) { p = nl + 1; continue; } break; }

        memset(line, ' ', sizeof(line));

        if (first) {
            memcpy(line, p, (size_t)(l < 197 ? l : 197));
            memcpy(line + 136, qid, 10);
            line[161] = v161;
            memcpy(line + 178, v178, 4);
            line[EWGUI_ARC_MANUAL_OFF] = manual;
            {
                int vi;
                for (vi = 0; vi < EWGUI_ARC_VMODEL_LEN && g_sel_model[vi]; vi++)
                    line[EWGUI_ARC_VMODEL_OFF + vi] = g_sel_model[vi];
            }
            /* NLLoc escribe 'E' para el este y BLANCO para el oeste
               (NLLocLib.c:12965); csnloc/csnhypodbp usan 'W'. Normalizamos. */
            if (line[26] != 'E') line[26] = 'W';
            memcpy(tmp + tlen, line, 197); tlen += 197; tmp[tlen++] = '\n';

            /* Linea 2 "$1": resumen obligatorio del ARC archive-2000. */
            memset(line, ' ', sizeof(line));
            line[0] = '$'; line[1] = '1';
            memcpy(tmp + tlen, line, 197); tlen += 197; tmp[tlen++] = '\n';
            first = 0;
        } else if (p[0] != '$' && l >= 34 &&
                   (p[14] == 'P' || p[14] == 'S')) {
            /* Fase. Normaliza el tiempo a SS.ss y rescata red/COMP3/LOC del
               ARC de ENTRADA: NLLoc los deja en blanco (NLLocLib.c:13171). */
            memcpy(line, p, (size_t)(l < 114 ? l : 114));
            ewgui_arc_normalize_phase_time(line);
            {
                char sta[6], net[3], chan[4], loc[3];

                memcpy(sta, line, 5); sta[5] = '\0';
                if (arc_in_scl(arc_in, in_len, sta, line[14],
                               net, chan, loc)) {
                    memcpy(line + 5,   net,  2);
                    memcpy(line + 9,   chan, 3);
                    memcpy(line + 111, loc,  2);
                }
            }
            {
                char cont[200];

                /* La continuacion lleva el MISMO SCNL que la fase, que ya se
                   rescato del ARC de entrada (NLLoc deja red/canal/loc en
                   blanco). Construirla desde `p` la dejaria sin SCNL. */
                memset(cont, ' ', sizeof(cont));
                memcpy(cont, line, 5);
                memcpy(cont + 5, line + 5, 2);
                memcpy(cont + 9, line + 9, 3);
                cont[104] = '$'; cont[105] = '1';
                memcpy(cont + 111, line + 111, 2);

                memcpy(tmp + tlen, line, 114); tlen += 114; tmp[tlen++] = '\n';
                memcpy(tmp + tlen, cont, 114); tlen += 114; tmp[tlen++] = '\n';
            }
        }
        /* Cualquier otra linea ('$', terminador) se descarta. */

        if (!nl) break;
        p = nl + 1;
    }

    /* ---- terminador de fases ---- */
    if (tlen + 115 < MAX_ARC) {
        memset(tmp + tlen, ' ', 114);
        tlen += 114; tmp[tlen++] = '\n';
    }
    memcpy(arc, tmp, (size_t)tlen);
    arc[tlen] = '\0';
    return tlen;
}

/* Una linea de log por refinamiento, con entrada y salida. */
static void log_result(const char *mod, const char *arc_in, int in_len,
                       const char *arc_out, int out_len, long dt_ms)
{
    double ilat=0, ilon=0, iz=0, irms=0, igap=0;
    double olat=0, olon=0, oz=0, orms=0, ogap=0;
    int    inph=0, onph=0;
    char   qid[24] = "?", ver[16] = "?";

    arc_header(arc_in, in_len, &ilat, &ilon, &iz, &inph, &irms, &igap);
    arc_header(arc_out, out_len, &olat, &olon, &oz, &onph, &orms, &ogap);
    arc_parse_id(arc_in, in_len, qid, sizeof(qid), ver, sizeof(ver));

    logit("t", "%s: LOC ev=%s v=%s in{nph=%d lat=%.3f lon=%.3f z=%.2f rms=%.2f} "
               "out{nph=%d lat=%.3f lon=%.3f z=%.2f rms=%.2f gap=%.0f} dt_ms=%ld\n",
          mod, qid, ver, inph, ilat, ilon, iz, irms,
          onph, olat, olon, oz, orms, ogap, dt_ms);
}

/* Recorre las lineas de fase del ARC y escribe NLLOC_OBS en `path`.        */
static int write_obs(const char *msg, int len, const char *path)
{
    FILE *fp = fopen(path, "w");
    const char *p = msg;
    const char *end = msg + len;
    int nph = 0;
    double sig_p = (ObsSigmaP > 0.0) ? ObsSigmaP : 0.10;
    double sig_s = (ObsSigmaS > 0.0) ? ObsSigmaS : 0.20;

    if (!fp) return -1;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        int l = nl ? (int)(nl - p) : (int)(end - p);
        if (l >= 114 && p[0] != '$' && (p[14] == 'P' || p[14] == 'S')) {
            char sta[8], chan[8], phase[4];
            char date[16], hhmm[8];
            char wc;
            double ss, wmult = 1.0, sigma;
            /* linea de fase ARC: sta[0:5] net[5:7] chan[9:12] fase[14] time[17:34] */
            phase[0] = p[14]; phase[1] = '\0';
            /* Peso asignado: LPWT (P, offset 16) o LSWT (S, offset 49).
               OJO: en tarjetas S de csnhypodbp_arc_build p[16] es '4' para
               inhibir la rama P de HYPOINVERSE; el peso S real va en p[49]. */
            wc = (phase[0] == 'S') ? p[49] : p[16];
            if (wc == '4' || wc == '9') {
                if (!nl) break;
                p = nl + 1;
                continue;
            }
            if      (wc == '1') wmult = 1.5;
            else if (wc == '2') wmult = 2.5;
            else if (wc == '3') wmult = 4.0;
            sigma = ((phase[0] == 'S') ? sig_s : sig_p) * wmult;

            memcpy(sta, p, 5); sta[5] = '\0';
            memcpy(chan, p + 9, 3); chan[3] = '\0';
            /* Canal en blanco => la linea quedaria con 13 campos y NLLoc
               descartaria el arribo (ReadArrival exige 14). */
            if (chan[0] == ' ') snprintf(chan, sizeof(chan), "?");
            memcpy(date, p + 17, 8); date[8] = '\0';
            memcpy(hhmm, p + 25, 4); hhmm[4] = '\0';
            {
                char sec[8];
                memcpy(sec, p + 29, 5); sec[5] = '\0';
                ss = atof(sec);
            }
            fprintf(fp, "%-5s ? %-3s ? %s ? %s %s %7.3f GAU %.3f 0.0 0.0 0.0\n",
                    sta, chan, phase, date, hhmm, ss, sigma);
            nph++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    fclose(fp);
    return nph;
}

/* ------------------------------------------------------------------------- */
/* Control de NLLoc: copia la plantilla reemplazando LOCFILES               */
/*                                                                            */
/* Si `LocGridKm > 0` y el modelo elegido es una banda, ademas RE-CENTRA el   */
/* LOCGRID en el epicentro de entrada (recortado al alcance del modelo).      */
/* ------------------------------------------------------------------------- */
static int build_control(const char *tmpl, const char *out,
                         const char *obs, const char *ttroot, const char *outroot,
                         double epi_lat, double epi_lon, double epi_z,
                         char *why, size_t whyn)
{
    FILE *fi = fopen(tmpl, "r");
    FILE *fo = NULL;
    char  line[2048];
    int   replaced = 0, trans = 0, grid = 0, locsearch = 0, hypout = 0;
    double tlat = 0.0, tlon = 0.0, spacing = FixDepthSpacingKm;
    int   have_trans = 0;

    (void)epi_z;
    if (!fi) {
        if (why && whyn) snprintf(why, whyn, "no se pudo abrir la plantilla <%s>", tmpl);
        return -1;
    }
    fo = fopen(out, "w");
    if (!fo) {
        fclose(fi);
        if (why && whyn) snprintf(why, whyn, "no se pudo escribir control <%s>", out);
        return -1;
    }
    if (FixedDepthKm >= 0.0 && !(spacing > 0.0)) {
        logit("et", "nlloc_ring: FixDepthSpacingKm <= 0; uso 0.1 km\n");
        spacing = 0.1;
    }
    while (fgets(line, sizeof(line), fi)) {
        if (!replaced && strncmp(line, "LOCFILES", 8) == 0) {
            fprintf(fo, "LOCFILES %s NLLOC_OBS %s %s 0\n", obs, ttroot, outroot);
            replaced = 1;
            continue;
        }
        /* nlloc_bridge extrae la solucion directo en memoria (return_locations=1):
           con Debug < 2 suprimimos la escritura de .scat/.hdr/.hyp/.stat a disco
           para no acumular miles de ficheros en WorkDir/loc/. */
        if (strncmp(line, "LOCHYPOUT", 9) == 0) {
            hypout = 1;
            if (Debug < 2) {
                fputs("LOCHYPOUT NONE\n", fo);
                continue;
            }
        }
        /* El origen del TRANS de la banda hace falta para pasar el epicentro a
           la grilla en km; la linea TRANS va antes del LOCGRID. */
        if (strncmp(line, "TRANS", 5) == 0) {
            if (sscanf(line, "TRANS SIMPLE %lf %lf", &tlat, &tlon) == 2)
                have_trans = 1;
            if (HaveTrans && g_use_global_grid && !trans) {
                fprintf(fo, "TRANS SIMPLE %.6f %.6f 0.0\n", TransLat, TransLon);
                trans = 1;
                continue;
            }
        }
        if (strncmp(line, "LOCGRID", 7) == 0 && !grid) {
            char buf[2048];

            if (HaveLocGrid && g_use_global_grid) {
                snprintf(buf, sizeof(buf),
                         "LOCGRID %d %d %d %.4f %.4f %.4f %.4f %.4f %.4f PROB_DENSITY SAVE\n",
                         LG_nx, LG_ny, LG_nz, LG_x0, LG_y0, LG_z0, LG_dx, LG_dy, LG_dz);
            } else if (LocGridKm > 0.0 && have_trans && !g_use_global_grid) {
                int    nx, ny, nz, n;
                double x0, y0, z0, dx, dy, dz;
                char   rest[128] = "";
                n = sscanf(line,
                           "LOCGRID %d %d %d %lf %lf %lf %lf %lf %lf%127[^\n]",
                           &nx, &ny, &nz, &x0, &y0, &z0, &dx, &dy, &dz, rest);
                if (n >= 9 && nx > 0 && ny > 0 && dx > 0.0 && dy > 0.0) {
                    int    nx2, ny2;
                    double klon, xe, ye, xa, xb, ya, yb;
                    klon = 111.32 * cos(tlat * RAD);
                    xe = (epi_lon - tlon) * klon;
                    ye = (epi_lat - tlat) * 111.32;
                    nx2 = (int)(LocGridKm / dx) + 1;
                    ny2 = (int)(LocGridKm / dy) + 1;
                    if (nx2 > nx) nx2 = nx;
                    if (ny2 > ny) ny2 = ny;
                    if (nx2 < 3) nx2 = (nx < 3 ? nx : 3);
                    if (ny2 < 3) ny2 = (ny < 3 ? ny : 3);
                    xa = x0; xb = x0 + (nx - nx2) * dx;
                    ya = y0; yb = y0 + (ny - ny2) * dy;
                    x0 = xe - (nx2 - 1) * dx / 2.0;
                    y0 = ye - (ny2 - 1) * dy / 2.0;
                    if (x0 < xa) x0 = xa; else if (x0 > xb) x0 = xb;
                    if (y0 < ya) y0 = ya; else if (y0 > yb) y0 = yb;
                    /* En Z se conserva todo el espesor [z0, z0+(nz-1)*dz] del
                       modelo 3D para no recortar sismos profundos de subduccion
                       cuando la semilla inicial viene superficial. */
                    snprintf(buf, sizeof(buf),
                             "LOCGRID %d %d %d %.4f %.4f %.4f %.4f %.4f %.4f%s\n",
                             nx2, ny2, nz, x0, y0, z0, dx, dy, dz, rest);
                    if (Debug >= 1)
                        logit("t", "nlloc_ring: LOCGRID %.0f km centrado en "
                                   "%.3f/%.3f -> %dx%d desde %.1f/%.1f/%.1f km\n",
                              LocGridKm, epi_lat, epi_lon, nx2, ny2,
                              x0, y0, z0);
                } else {
                    snprintf(buf, sizeof(buf), "%s", line);
                }
            } else {
                snprintf(buf, sizeof(buf), "%s", line);
            }

            /* Profundidad fija: 2 nodos z centrados en el valor pedido. Aplica
               tanto al LOCGRID global como al de una plantilla de banda. */
            if (FixedDepthKm >= 0.0) {
                char fixed[2048];

                if (nlloc_locgrid_fixdepth(buf, fixed, sizeof(fixed),
                                           FixedDepthKm, spacing) == 0)
                    fputs(fixed, fo);
                else
                    fputs(buf, fo);
            } else {
                fputs(buf, fo);
            }
            grid = 1;
            continue;
        }
        if (strncmp(line, "LOCSEARCH", 9) == 0 && !locsearch) {
            char current[2048];
            const char *src = line;

            locsearch = 1;
            if (LocSearch[0] && !g_use_global_grid) {
                if (nlloc_locsearch_set(line, LocSearch, current,
                                        sizeof(current)) != 0) {
                    if (why && whyn) snprintf(why, whyn, "LocSearch invalido");
                    logit("et", "nlloc_ring: no pude aplicar LocSearch\n");
                    fclose(fi);
                    fclose(fo);
                    return -1;
                }
                src = current;
            }
            if (FixedDepthKm >= 0.0) {
                char fixed[2048];

                if (nlloc_locsearch_fixz(src, fixed, sizeof(fixed)) == 0) {
                    fputs(fixed, fo);
                    continue;
                }
            }
            fputs(src, fo);
            continue;
        }
        fputs(line, fo);
    }
    if (!hypout && Debug < 2)
        fputs("LOCHYPOUT NONE\n", fo);
    fclose(fi);
    fclose(fo);
    if (!replaced) {
        if (why && whyn) snprintf(why, whyn, "la plantilla <%s> no tiene LOCFILES", tmpl);
        return -1;
    }
    if (FixedDepthKm >= 0.0 && !grid) {
        if (why && whyn)
            snprintf(why, whyn, "la plantilla <%s> no tiene LOCGRID para fijar profundidad", tmpl);
        logit("et", "nlloc_ring: la plantilla <%s> no tiene LOCGRID: "
                    "no puedo fijar la profundidad\n", tmpl);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Estaciones unicas del ARC (mismas lineas de fase que usa write_obs).       */
/* ------------------------------------------------------------------------- */
static int arc_stations(const char *msg, int len, char stas[][6], int max)
{
    const char *p = msg, *end = msg + len;
    int n = 0;

    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        int l = nl ? (int)(nl - p) : (int)(end - p);
        if (l >= 114 && p[0] != '$' && (p[14] == 'P' || p[14] == 'S')) {
            char wc = (p[14] == 'S') ? p[49] : p[16];
            char s[6];
            int i, dup = 0;
            if (wc == '4' || wc == '9') {
                if (!nl) break;
                p = nl + 1;
                continue;
            }
            memcpy(s, p, 5);
            s[5] = '\0';
            for (i = 4; i >= 0 && s[i] == ' '; i--) s[i] = '\0';
            for (i = 0; i < n; i++) if (strcmp(stas[i], s) == 0) { dup = 1; break; }
            if (!dup && s[0] != '\0' && n < max) { snprintf(stas[n], 6, "%s", s); n++; }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return n;
}

/* Cache en RAM de presencia de grillas .time.hdr por (banda, estacion): evita
 * repetir cientos de access() sobre DrvFS (/mnt/d) en cada localizacion. */
typedef struct {
    char     sta[6];
    uint32_t checked_mask;
    uint32_t present_mask;
} BandStaCache;
#define BAND_CACHE_CAP 512
static BandStaCache g_band_cache[BAND_CACHE_CAP];
static int          g_band_cache_n = 0;

static int band_has_sta(int bidx, const char *ttroot, const char *sta)
{
    char path[2 * MAX_STR];
    int k, ok = 0;
    uint32_t bit = (bidx >= 0 && bidx < 32) ? (1u << bidx) : 0u;
    BandStaCache *ce = NULL;

    if (bit) {
        for (k = 0; k < g_band_cache_n; k++) {
            if (strcmp(g_band_cache[k].sta, sta) == 0) {
                ce = &g_band_cache[k];
                break;
            }
        }
        if (ce && (ce->checked_mask & bit))
            return (ce->present_mask & bit) ? 1 : 0;
        if (!ce && g_band_cache_n < BAND_CACHE_CAP) {
            ce = &g_band_cache[g_band_cache_n++];
            memset(ce, 0, sizeof(*ce));
            snprintf(ce->sta, sizeof(ce->sta), "%.5s", sta);
        }
    }

    snprintf(path, sizeof(path), "%s.P.%.5s.time.hdr", ttroot, sta);
    if (access(path, R_OK) == 0) {
        ok = 1;
    } else {
        snprintf(path, sizeof(path), "%s.S.%.5s.time.hdr", ttroot, sta);
        if (access(path, R_OK) == 0) ok = 1;
    }

    if (ce && bit) {
        ce->checked_mask |= bit;
        if (ok) ce->present_mask |= bit;
    }
    return ok;
}

/* Cuantas de las estaciones del evento tienen grilla de tiempos en la banda. */
static int band_covers(int bidx, const char *ttroot, char stas[][6], int nsta)
{
    int i, c = 0;

    for (i = 0; i < nsta; i++)
        if (band_has_sta(bidx, ttroot, stas[i])) c++;
    return c;
}

/* ------------------------------------------------------------------------- */
/* Elige TtimeRoot + plantilla de control.                                    */
/*                                                                            */
/* Las bandas 3D se SOLAPAN, asi que varias contienen el epicentro. Quedarse  */
/* con la primera es un error: un evento en el borde sur de una banda puede   */
/* tener TODAS sus estaciones en la banda vecina, y entonces esa banda no le  */
/* da ni un tiempo de viaje -> NLLoc se queda sin observaciones y el evento   */
/* se pierde en silencio. Ahora, entre las bandas que contienen el epicentro, */
/* gana la que cubre mas estaciones del evento (empate -> la primera, como    */
/* antes). Sin bandas usa las claves globales, y si el evento cae fuera de    */
/* todas usa el fallback (si esta definido).                                  */
/* ------------------------------------------------------------------------- */
static int select_model(double lat, double lon, char stas[][6], int nsta,
                        char *ttroot, char *tmpl)
{
    int i, best = -1, bestc = -1;

    for (i = 0; i < nbands; i++) {
        int c;
        if (!(lat >= bands[i].latmin && lat <= bands[i].latmax &&
              lon >= bands[i].lonmin && lon <= bands[i].lonmax)) continue;
        c = (nsta > 0) ? band_covers(i, bands[i].ttroot, stas, nsta) : 0;
        if (c > bestc) { bestc = c; best = i; }
    }
    if (best >= 0) {
        snprintf(ttroot, MAX_STR, "%s", bands[best].ttroot);
        snprintf(tmpl,   MAX_STR, "%s", bands[best].ctl);
        g_use_global_grid = 0;   /* la banda trae su propio TRANS/LOCGRID */
        snprintf(g_sel_model, sizeof g_sel_model, "%s", bands[best].name);
        if (Debug >= 1)
            logit("t", "nlloc_ring: banda %s (cubre %d/%d estaciones)\n",
                  bands[best].name, bestc, nsta);
        return 0;
    }
    if (nbands == 0) {
        snprintf(ttroot, MAX_STR, "%s", TtimeRoot);
        snprintf(tmpl,   MAX_STR, "%s", ControlFile);
        g_use_global_grid = 1;
        snprintf(g_sel_model, sizeof g_sel_model, "1D");
        return 0;
    }
    if (FallbackCtl[0] != '\0') {
        snprintf(ttroot, MAX_STR, "%s", FallbackTtRoot);
        snprintf(tmpl,   MAX_STR, "%s", FallbackCtl);
        g_use_global_grid = 1;
        snprintf(g_sel_model, sizeof g_sel_model, "1D");
        if (Debug >= 1) logit("t", "nlloc_ring: fuera de banda -> fallback\n");
        return 0;
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Localiza un ARC. Devuelve 0 y llena arc_out si hubo refinamiento.         */
/* `why` (opcional) recibe el motivo del fallo: el modo offline lo imprime en  */
/* stderr, para no dejar un "sin localizacion" mudo.                          */
/* ------------------------------------------------------------------------- */
static void status(unsigned char type, short ierr);

static long monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

#define ARC_WHY(...) do { if (why && whyn) snprintf(why, whyn, __VA_ARGS__); } while (0)

static int locate_arc(const char *arc_in, int in_len, char *arc_out, int *out_len,
                      char *why, size_t whyn)
{
    char obs[MAX_STR], ctl[MAX_STR], arcname[MAX_STR], outroot_eff[MAX_STR];
    char tmpl[MAX_STR], ttroot[MAX_STR];
    char stas[MAX_STA][6];
    char *nllarc;
    FILE *fp;
    size_t n;
    int    nph, nsta;
    double lat, lon, z, rms;
    int    nhead;
    long   t0_ms;

    if (arc_header(arc_in, in_len, &lat, &lon, &z, &nhead, &rms, NULL) != 0) {
        ARC_WHY("header del ARC ilegible (%d bytes)", in_len);
        return -1;
    }
    (void)nhead;
    (void)rms;
    if (HaveGrid && !(lat >= GLatMin && lat <= GLatMax &&
                      lon >= GLonMin && lon <= GLonMax)) {
        ARC_WHY("fuera de GridFile: lat=%.3f lon=%.3f", lat, lon);
        if (Debug >= 1) logit("t", "nlloc_ring: fuera de region lat=%.3f lon=%.3f\n", lat, lon);
        return -1;
    }
    nsta = arc_stations(arc_in, in_len, stas, MAX_STA);
    if (select_model(lat, lon, stas, nsta, ttroot, tmpl) != 0) {
        ARC_WHY("sin banda ni fallback para lat=%.3f lon=%.3f (%d estaciones)",
                lat, lon, nsta);
        if (Debug >= 1) logit("t", "nlloc_ring: sin banda ni fallback lat=%.3f lon=%.3f\n", lat, lon);
        return -1;
    }

    if (g_offline_stdin) {
        int pid_i = (int)getpid();
        snprintf(obs, sizeof(obs), "obs.%d.nll", pid_i);
        snprintf(ctl, sizeof(ctl), "nll_ring.%d.in", pid_i);
        snprintf(outroot_eff, sizeof(outroot_eff), "%.*s.%d",
                 (int)(sizeof(outroot_eff) - 16), OutRoot, pid_i);
    } else {
        snprintf(obs, sizeof(obs), "obs.nll");
        snprintf(ctl, sizeof(ctl), "nll_ring.in");
        snprintf(outroot_eff, sizeof(outroot_eff), "%s", OutRoot);
    }

    nph = write_obs(arc_in, in_len, obs);
    if (nph <= 0 || (MinPhases > 0 && nph < MinPhases)) {
        if (g_offline_stdin) remove(obs);
        if (nph <= 0)
            ARC_WHY("0 fases utiles en el ARC");
        else
            ARC_WHY("MinPhases: %d fases en el ARC < %d", nph, MinPhases);
        if (Debug >= 1) logit("t", "nlloc_ring: ARC con %d fases utiles (MinPhases=%d)\n", nph, MinPhases);
        return -1;
    }

    if (build_control(tmpl, ctl, obs, ttroot, outroot_eff, lat, lon, z,
                      why, whyn) != 0) {
        logit("et", "nlloc_ring: %s\n", (why && why[0]) ? why : "error en plantilla");
        if (g_offline_stdin) { remove(obs); remove(ctl); }
        return -1;
    }

    snprintf(arcname, sizeof(arcname), "%.*s.sum.grid0.loc.arc",
             (int)(sizeof(arcname) - 20), outroot_eff);
    remove(arcname);   /* si NLLoc no lo reescribe no reutilizamos el evento previo */

    t0_ms = monotonic_ms();

    /* NLLoc en un proceso HIJO: si la libreria llama exit()/abort() con un
       evento problematico, el modulo no muere (mismo criterio que hyp2000_ring). */
    {
        pid_t pid = fork();
        int   wstatus = 0;
        if (pid < 0) {
            if (g_offline_stdin) { remove(obs); remove(ctl); }
            ARC_WHY("fork fallo");
            logit("et", "nlloc_ring: fork fallo\n");
            return -1;
        }
        if (pid == 0) {
            int brc;
            /* NLLoc traza a stdout; el modo offline imprime el ARC refinado en
               stdout, asi que la chachara del motor va a /dev/null. */
            if (freopen("/dev/null", "w", stdout) == NULL)
                fprintf(stderr, "nlloc_ring: no pude silenciar stdout\n");
            brc = nlloc_run_and_write_arc(ctl, arc_in, in_len, arcname);
            _exit(brc == 0 ? 0 : (brc == -2 ? 3 : 2));
        }
        for (;;) {
            pid_t w = waitpid(pid, &wstatus, WNOHANG);
            if (w == pid) break;
            if (w < 0) {
                if (errno == EINTR) continue;
                if (g_offline_stdin) { remove(obs); remove(ctl); remove(arcname); }
                ARC_WHY("waitpid fallo");
                logit("et", "nlloc_ring: waitpid fallo\n");
                return -1;
            }
            if (OutKey != -1 && HeartbeatInt > 0 &&
                time(NULL) - g_last_beat >= HeartbeatInt) {
                g_last_beat = time(NULL);
                status(TypeHeartbeat, 0);
            }
            if (EngineTimeoutSec > 0 &&
                monotonic_ms() - t0_ms > (long)EngineTimeoutSec * 1000L) {
                kill(pid, SIGKILL);
                (void)waitpid(pid, &wstatus, 0);
                if (g_offline_stdin) { remove(obs); remove(ctl); remove(arcname); }
                ARC_WHY("timeout del motor (%d s)", EngineTimeoutSec);
                logit("et", "nlloc_ring: timeout de NLLoc (%d s); evento descartado\n",
                      EngineTimeoutSec);
                return -1;
            }
            sleep_ew(20);
        }
        g_last_dt_ms = monotonic_ms() - t0_ms;

        if (!WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
            if (g_offline_stdin) { remove(obs); remove(ctl); remove(arcname); }
            if (WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 3) {
                ARC_WHY("NLLoc marco la solucion como ABORTED/REJECTED");
                if (Debug >= 1)
                    logit("t", "nlloc_ring: solucion ABORTED/REJECTED; evento descartado\n");
            } else if (WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 2) {
                ARC_WHY("NLLoc no produjo solucion utilizable");
                if (Debug >= 1)
                    logit("t", "nlloc_ring: NLLoc sin solucion utilizable\n");
            } else {
                ARC_WHY("NLLoc termino anormalmente (status=0x%x)", (unsigned)wstatus);
                logit("et", "nlloc_ring: NLLoc termino anormalmente (status=0x%x); evento descartado\n",
                      (unsigned)wstatus);
            }
            return -1;
        }
    }
    if (Debug >= 1) logit("t", "nlloc_ring: NLLoc ok (%d fases, %ld ms)\n", nph, g_last_dt_ms);

    fp = fopen(arcname, "r");
    if (!fp) {
        if (g_offline_stdin) { remove(obs); remove(ctl); }
        ARC_WHY("NLLoc no escribio el ARC de salida <%s>", arcname);
        if (Debug >= 1) logit("t", "nlloc_ring: sin ARC de salida <%s>\n", arcname);
        return -1;
    }
    nllarc = (char *)malloc(MAX_ARC);
    if (!nllarc) {
        fclose(fp);
        if (g_offline_stdin) { remove(obs); remove(ctl); remove(arcname); }
        ARC_WHY("sin memoria");
        return -1;
    }
    n = fread(nllarc, 1, MAX_ARC - 1, fp);
    fclose(fp);
    if (g_offline_stdin) {
        remove(obs);
        remove(ctl);
        remove(arcname);
    }
    nllarc[n] = '\0';
    if (n == 0) {
        ARC_WHY("ARC de salida vacio <%s>", arcname);
        if (Debug >= 1) logit("t", "nlloc_ring: ARC de salida vacio <%s>\n", arcname);
        free(nllarc); return -1;
    }

    /* La validacion rms/nph/gap la hace el motor vivo comun (live_refine) o,
       en offline, el llamador de locate_arc. Aqui solo se devuelve la salida
       cruda del motor. */
    memcpy(arc_out, nllarc, n);
    arc_out[n] = '\0';
    *out_len = (int)n;
    free(nllarc);
    return 0;
}

static void status(unsigned char type, short ierr)
{
    MSG_LOGO logo;
    char     msg[256];
    logo.instid = MyInstId;
    logo.mod    = MyModId;
    logo.type   = type;
    snprintf(msg, sizeof(msg), "%ld %d\n", (long)time(NULL), (int)ierr);
    if (tport_putmsg(&OutRegion, &logo, (long)strlen(msg), msg) != PUT_OK)
        logit("et", "nlloc_ring: fallo enviando mensaje tipo %d\n", type);
}

/* ------------------------------------------------------------------------- */
/* Publicacion del ARC refinado en OutRing (HYPO_RING_REF).                   */
/* ------------------------------------------------------------------------- */
static int emit_arc(char *arc, int len,
                    const char *arc_in, int in_len, long dt_ms)
{
    MSG_LOGO logo;
    logo.instid = MyInstId;
    logo.mod    = MyModId;
    logo.type   = TypeHyp2000Arc;
    if (tport_putmsg(&OutRegion, &logo, (long)len, arc) != PUT_OK) {
        logit("et", "nlloc_ring: fallo escribiendo ARC refinado\n");
        return -1;
    }
    log_result("nlloc_ring", arc_in, in_len, arc, len, dt_ms);
    if (Debug >= 1)
        logit("t", "nlloc_ring: ARC refinado (%d bytes) -> %s\n", len, OutRingName);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Motor vivo compartido (csnloc/live_refine): callbacks de NLLoc.            */
/* ------------------------------------------------------------------------- */
static int live_locate_cb(void *ud, const char *in, int in_len,
                          char *out, int out_cap, int *out_len)
{
    char why[256] = "";
    int rc;

    (void)ud;
    (void)out_cap;
    rc = locate_arc(in, in_len, out, out_len, why, sizeof why);
    if (rc != 0 && Debug >= 1)
        logit("t", "nlloc_ring: %s\n", why[0] ? why : "sin localizacion");
    return rc;
}

static int live_rewrite_cb(void *ud, char *arc, int cap, int len,
                           const char *in, int in_len)
{
    (void)ud;
    (void)cap;
    return arc_rewrite_id(arc, len, in, in_len);
}

static int live_publish_cb(void *ud, const char *in, int in_len,
                           const char *out, int out_len)
{
    (void)ud;
    return emit_arc((char *)out, out_len, in, in_len, g_last_dt_ms);
}

static int live_region_cb(void *ud, double lat, double lon)
{
    (void)ud;
    if (!HaveGrid) return 1;
    return lat >= GLatMin && lat <= GLatMax &&
           lon >= GLonMin && lon <= GLonMax;
}

static int live_start(void)
{
    LiveRefineOps ops;

    memset(&ops, 0, sizeof(ops));
    ops.locate    = live_locate_cb;
    ops.rewrite   = live_rewrite_cb;
    ops.publish   = live_publish_cb;
    ops.in_region = live_region_cb;
    ops.stations  = &LiveStations;
    ops.tt        = &LiveTT;
    ops.assoc.lookback_sec = LivePickLookbackSec;
    ops.assoc.res_p_sec    = LivePickResidualSecP;
    ops.assoc.res_s_sec    = LivePickResidualSecS;
    ops.check.min_phases   = MinPhases;
    ops.check.max_rms      = MaxRMS;
    ops.check.max_gap_deg  = MaxGapDeg;
    ops.recalc_sec    = LiveRecalcSec;
    ops.max_iter      = LiveMaxIter;
    ops.n_retry       = LiveNRetry;
    ops.max_events    = 64;
    ops.debug         = Debug;
    ops.event_ttl_sec = LiveEventTTLSec;
    ops.tag           = "nlloc_ring";
    g_live = live_refine_new(&ops);
    return g_live ? 0 : -1;
}

/* Carga metadatos/tiempos y anillos del modo vivo. Si algo falla se degrada a
 * live_usage=0 (el modulo sigue vivo para el locate manual/offline), igual que
 * hyp2000_ring. */
static int live_setup(void)
{
    const char *ewp = getenv("EW_PARAMS");
    char sta_path[2 * MAX_STR];

    if (StaFile[0] == '/' || StaFile[0] == '.')
        snprintf(sta_path, sizeof(sta_path), "%s", StaFile);
    else
        snprintf(sta_path, sizeof(sta_path), "%s/%s",
                 (ewp && ewp[0]) ? ewp : ".", StaFile);
    if (Stations_Load(sta_path, &LiveStations) != 0) {
        logit("e", "nlloc_ring: no se pudo cargar StaFile <%s>\n", sta_path);
        return -1;
    }
    if (TTModel_Init(&LiveTT, (ewp && ewp[0]) ? ewp : "../params",
                     TauModel, 0.0, 180.0, 0.5) != 0) {
        logit("e", "nlloc_ring: no se pudo cargar TauTable <%s>\n", TauModel);
        return -1;
    }
    LiveTTReady = 1;

    if (GetType("TYPE_PICK_SCNL", &TypePickSCNL) != 0) {
        logit("e", "nlloc_ring: GetType PICK_SCNL\n");
        return -1;
    }
    PickKey = GetKey(InPickRingName);
    if (PickKey == -1) {
        logit("e", "nlloc_ring: anillo de picks invalido <%s>\n",
              InPickRingName);
        return -1;
    }
    if (live_start() != 0) {
        logit("e", "nlloc_ring: no se pudo iniciar el motor vivo\n");
        return -1;
    }
    tport_attach(&PickRegion, PickKey);
    PickAttached = 1;
    ConfKey = GetKey(ConfRingName);
    if (ConfKey != -1) {
        tport_attach(&ConfRegion, ConfKey);
        ConfAttached = 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* mkdir -p                                                                  */
/* ------------------------------------------------------------------------- */
/* Crea el directorio (y sus padres) si no existe. 0 = existe o se creo.      */
static int mkdir_p(const char *path)
{
    char       tmp[MAX_STR];
    char      *p;
    size_t     len;
    struct stat st;

    if (!path || !path[0]) return -1;
    if (stat(path, &st) == 0) return S_ISDIR(st.st_mode) ? 0 : -1;

    snprintf(tmp, sizeof(tmp), "%s", path);
    len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';

    for (p = tmp + 1; *p != '\0'; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
    return 0;
}

static int ring_msg_ready(int rc, const char *ring)
{
    if (rc == GET_OK) return 1;
    if (rc == GET_MISS || rc == GET_MISS_LAPPED ||
        rc == GET_MISS_SEQGAP || rc == GET_NOTRACK) {
        logit("t", "nlloc_ring: aviso tport_getmsg rc=%d en %s\n", rc, ring);
        return 1;
    }
    if (rc == GET_TOOBIG) {
        logit("et", "nlloc_ring: mensaje demasiado grande en %s\n", ring);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    MSG_LOGO     reclogo, getlogo[1];
    long         recsize;
    unsigned char msg[MAX_MSG];
    pid_t        MyPid = getpid();

    if (argc < 2) {
        fprintf(stderr, "Uso: nlloc_ring <config.d> [arcfile|- [--workdir <dir>] [--fixed-depth <km>] [--no-log]]\n");
        return 1;
    }
    if (read_config(argv[1]) != 0) return 1;
    if (argc >= 3) {
        int ai;
        for (ai = 3; ai < argc; ai++) {
            if (strcmp(argv[ai], "--workdir") == 0 && ai + 1 < argc) {
                snprintf(WorkDir, sizeof(WorkDir), "%s", argv[++ai]);
            } else if (strcmp(argv[ai], "--fixed-depth") == 0 && ai + 1 < argc) {
                FixedDepthKm = atof(argv[++ai]);
            } else if (strcmp(argv[ai], "--no-log") == 0) {
                LogFile = 0;
            } else {
                fprintf(stderr, "nlloc_ring: opcion offline desconocida <%s>\n", argv[ai]);
                return 1;
            }
        }
    }
    {
        CsnhypodbpLocator locs[8];
        int n = 0;

        if (csnhypodbp_locator_load_default(locs, &n, 8) == 0) {
            int k = csnhypodbp_locator_find(locs, n, "nlloc_ring");

            if (k >= 0) {
                LiveUsage = locs[k].live_usage;
                LiveRecalcSec = locs[k].time_recalc_live > 0
                                    ? locs[k].time_recalc_live : 90;
                LiveNRetry = locs[k].n_retry;
            }
        }
    }
    if (OutRoot[0] == '\0' ||
        (nbands == 0 && FallbackCtl[0] == '\0' &&
         (ControlFile[0] == '\0' || TtimeRoot[0] == '\0'))) {
        fprintf(stderr, "nlloc_ring: faltan OutRoot y (ControlFile/TtimeRoot o ModelBand/ModelFallback)\n");
        return 1;
    }
    /* WorkDir: el modulo escribe obs.nll / nll_ring.in / <OutRoot> en su cwd. Es
       un directorio del PROPIO modulo (relativo a $EW_PARAMS: ../nlloc_ring),
       fuera de params/ y no versionado (runtime, ver .gitignore). */
    if (WorkDir[0] != '\0') {
        if (mkdir_p(WorkDir) != 0) {
            fprintf(stderr, "nlloc_ring: no se pudo crear el WorkDir %s\n", WorkDir);
            return 1;
        }
        if (chdir(WorkDir) != 0) {
            fprintf(stderr, "nlloc_ring: no se pudo chdir a %s\n", WorkDir); return 1;
        }
    }
    /* El motor escribe sus salidas bajo OutRoot (<OutRoot>.sum.grid0.loc.*, el
       scatter...): el directorio de OutRoot (p.ej. `loc/`) debe existir. */
    if (OutRoot[0] != '\0') {
        char  dir[MAX_STR];
        char *slash;
        snprintf(dir, sizeof(dir), "%s", OutRoot);
        slash = strrchr(dir, '/');
        if (slash != NULL) {
            *slash = '\0';
            if (mkdir_p(dir) != 0) {
                fprintf(stderr, "nlloc_ring: no se pudo crear %s\n", dir); return 1;
            }
        }
    }

    logit_init(argv[1], 0, 256, LogFile);

    /* Modo offline: nlloc_ring <config.d> <arcfile|-> -> ARC refinado a stdout. */
    if (argc >= 3) {
        int   is_stdin = (strcmp(argv[2], "-") == 0);
        FILE *fp = is_stdin ? stdin : fopen(argv[2], "r");
        char  in[MAX_ARC], out[MAX_ARC], why[512] = "";
        int   n = 0, on = 0;
        if (!fp) { fprintf(stderr, "nlloc_ring: no se pudo abrir %s\n", argv[2]); return 1; }
        g_offline_mode = 1;
        g_offline_stdin = is_stdin;
        while (n < (int)sizeof(in) - 1) {
            size_t r = fread(in + n, 1, sizeof(in) - 1 - (size_t)n, fp);
            if (r == 0) break;
            n += (int)r;
        }
        if (!is_stdin) fclose(fp);
        in[n] = '\0';
        if (locate_arc(in, n, out, &on, why, sizeof(why)) == 0 && on > 0) {
            on = arc_rewrite_id(out, on, in, n);
            if (on <= 0) {
                fprintf(stderr, "nlloc_ring: ARC no reescrito\n");
                return 2;
            }
            {
                LiveLocCheckCfg lc;
                LiveLocCheck    chk;

                memset(&lc, 0, sizeof(lc));
                lc.min_phases  = MinPhases;
                lc.max_rms     = MaxRMS;
                lc.max_gap_deg = MaxGapDeg;
                if (live_check_arc(out, on, &lc, &chk) != 0 || !chk.ok) {
                    fprintf(stderr, "nlloc_ring: salida invalida: %s\n",
                            chk.why[0] ? chk.why : "rms/nph/gap");
                    return 2;
                }
            }
            log_result("nlloc_ring", in, n, out, on, g_last_dt_ms);
            fwrite(out, 1, (size_t)on, stdout);
            return 0;
        }
        fprintf(stderr, "nlloc_ring: sin localizacion: %s\n",
                why[0] ? why : "causa desconocida");
        return 2;
    }

    if (GetLocalInst(&MyInstId) != 0)       { fprintf(stderr, "nlloc_ring: GetLocalInst\n"); return 1; }
    if (GetModId(MyModName, &MyModId) != 0) { fprintf(stderr, "nlloc_ring: GetModId %s\n", MyModName); return 1; }

    InKey  = GetKey(InRingName);
    OutKey = GetKey(OutRingName);
    if (InKey == -1)  { fprintf(stderr, "nlloc_ring: anillo invalido <%s>\n", InRingName);  return 1; }
    if (OutKey == -1) { fprintf(stderr, "nlloc_ring: anillo invalido <%s>\n", OutRingName); return 1; }
    if (GetType("TYPE_HYP2000ARC", &TypeHyp2000Arc) != 0) { fprintf(stderr, "nlloc_ring: GetType HYP2000ARC\n"); return 1; }
    if (GetType("TYPE_HEARTBEAT", &TypeHeartbeat) != 0)   { fprintf(stderr, "nlloc_ring: GetType HEARTBEAT\n"); return 1; }
    if (GetType("TYPE_ERROR", &TypeError) != 0)           { fprintf(stderr, "nlloc_ring: GetType ERROR\n"); return 1; }

    tport_attach(&InRegion, InKey);
    tport_attach(&OutRegion, OutKey);

    if (GridFile[0] != '\0') load_grid_bbox(GridFile);

    if (LiveUsage && live_setup() != 0) {
        logit("e", "nlloc_ring: modo vivo desactivado; sigue manual/offline\n");
        LiveUsage = 0;
    }
    if (LiveUsage)
        logit("t", "nlloc_ring: vivo live_usage=1 recalc=%ds n_retry=%d "
                   "lookback=%.0f resP=%.1f resS=%.1f picks=%s\n",
              LiveRecalcSec, LiveNRetry, LivePickLookbackSec,
              LivePickResidualSecP, LivePickResidualSecS, InPickRingName);

    logit("t", "nlloc_ring: iniciado (in=%s out=%s ctrl=%s tt=%s bandas=%d fallback=%s)\n",
          InRingName, OutRingName, ControlFile, TtimeRoot, nbands,
          FallbackCtl[0] ? FallbackCtl : "-");

    getlogo[0].instid = INST_WILDCARD;
    getlogo[0].mod    = MOD_WILDCARD;
    getlogo[0].type   = TypeHyp2000Arc;

    g_last_beat = time(NULL);
    while (tport_getflag(&OutRegion) != TERMINATE &&
           tport_getflag(&OutRegion) != MyPid) {
        int saturated = 0;

        if (time(NULL) - g_last_beat >= HeartbeatInt) {
            g_last_beat = time(NULL);
            status(TypeHeartbeat, 0);
        }
        if (!LiveUsage) {          /* locator sólo manual/offline */
            sleep_ew(200);
            continue;
        }
        {
            MSG_LOGO picklogo[1];
            MSG_LOGO plogo;
            int nb = 0, rc;

            picklogo[0].instid = INST_WILDCARD;
            picklogo[0].mod    = MOD_WILDCARD;
            picklogo[0].type   = TypePickSCNL;
            while (nb < 512) {
                rc = tport_getmsg(&PickRegion, picklogo, 1, &plogo, &recsize,
                                  (char *)msg, MAX_MSG - 1);
                if (rc == GET_NONE) break;
                if (ring_msg_ready(rc, InPickRingName) > 0) {
                    msg[recsize] = '\0';
                    live_refine_add_pick_msg(g_live, (char *)msg, (int)recsize);
                }
                nb++;
            }
            if (nb >= 512) saturated = 1;
        }
        {
            int nb = 0, rc;
            while (nb < 32) {
                rc = tport_getmsg(&InRegion, getlogo, 1, &reclogo, &recsize,
                                  (char *)msg, MAX_MSG - 1);
                if (rc == GET_NONE) break;
                if (ring_msg_ready(rc, InRingName) > 0) {
                    double lat, lon, z, rms, gap;
                    int nph;

                    msg[recsize] = '\0';
                    if (arc_header((char *)msg, (int)recsize, &lat, &lon, &z, &nph,
                                   &rms, &gap) != 0) {
                        logit("et", "nlloc_ring: ARC malformado (len=%ld)\n", recsize);
                    } else if (!live_region_cb(NULL, lat, lon)) {
                        if (Debug >= 1)
                            logit("t", "nlloc_ring: semilla fuera de region\n");
                    } else {
                        live_refine_seed(g_live, (char *)msg, (int)recsize,
                                         (int)reclogo.mod);
                    }
                }
                nb++;
            }
            if (nb >= 32) saturated = 1;
        }
        if (ConfAttached) {
            int nb = 0, rc;
            while (nb < 32) {
                rc = tport_getmsg(&ConfRegion, getlogo, 1, &reclogo, &recsize,
                                  (char *)msg, MAX_MSG - 1);
                if (rc == GET_NONE) break;
                if (ring_msg_ready(rc, ConfRingName) > 0) {
                    msg[recsize] = '\0';
                    live_refine_prefer(g_live, (char *)msg, (int)recsize,
                                       (int)reclogo.mod);
                }
                nb++;
            }
            if (nb >= 32) saturated = 1;
        }
        live_refine_tick(g_live, time(NULL));
        live_refine_prune(g_live, time(NULL));
        sleep_ew(saturated ? 10 : 200);
    }
    if (PickAttached) tport_detach(&PickRegion);
    if (ConfAttached) tport_detach(&ConfRegion);
    if (g_live) {
        live_refine_free(g_live);
        g_live = NULL;
    }
    if (LiveTTReady) TTModel_Free(&LiveTT);
    tport_detach(&InRegion);
    tport_detach(&OutRegion);
    logit("t", "nlloc_ring: terminando\n");
    return 0;
}
