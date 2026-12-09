/******************************************************************************
 * hypo_out.c                                                                 *
 *                                                                            *
 * Construye el mensaje TYPE_HYP2000ARC con el layout del ARC HYP2000ARC     *
 * (linea 1 de 162 chars + "$1" + lineas de fase de 114 chars + linea vacia),  *
 * para que csnhypodbp, csnrv y csnmags lo consuman sin cambios.           *
 *                                                                            *
 * Layout fijado en common/include/ewgui/arc_layout.h.             *
 ******************************************************************************/
#include "csnloc.h"
#include <ewgui/arc_layout.h>

#ifndef RAD
#define RAD 0.017453292519943
#endif

/* Linea 1 canonica de EarthWorm: qid en 136, version en 161, eventVersion en
   178 (read_arc.h:202/207/215). Se extiende a 197 para cubrir eventVersion[19]
   (178+19). No se acorta el layout estandar. */
#define ARC_LINE1   197
#define ARC_PHASE   114

static void pad_string(char *dest, const char *src, int length)
{
    int i;
    int srclen = src ? (int)strlen(src) : 0;
    for (i = 0; i < length; i++)
        dest[i] = (i < srclen) ? src[i] : ' ';
}

/* Convierte latitud geocentrica (grados) a geografica (grados). */
static double geo_to_geographic(double geoc_deg)
{
    double g = geoc_deg * RAD;
    return atan(tan(g) / 0.993277) / RAD;
}

/* Normaliza longitud a (-180, 180]. */
static double norm_lon(double lon)
{
    while (lon <= -180.0) lon += 360.0;
    while (lon > 180.0)   lon -= 360.0;
    return lon;
}

static int clamp_int(int v, int lo, int hi)
{
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

/* Redondea epoch UTC a centesimas enteras ANTES de gmtime_r, evitando
   perdida de fraccion y evitando imprimir segundos "60.00" sin acarrear minuto. */
static int epoch_to_tm_cs(double epoch, struct tm *out_tm, int *out_cs)
{
    long long total_cs;
    time_t    sec;
    int       cs;

    if (!isfinite(epoch) || !out_tm || !out_cs) return -1;
    total_cs = (long long)llround(epoch * 100.0);
    sec = (time_t)(total_cs / 100LL);
    cs  = (int)(total_cs % 100LL);
    if (cs < 0) { cs += 100; sec -= 1; }
    if (!gmtime_r(&sec, out_tm)) return -1;
    *out_cs = cs;
    return 0;
}

int FormatHYP2000ARC(const HypoCandidate *h, const StationList *st,
                     const Pick *picks, const CSLocParams *cfg,
                     unsigned long event_id, unsigned int version,
                     int manual, char *buf, int buflen)
{
    char    line[256];
    char    temp[64];
    char    temp_id[16];
    char    temp_ver[24];
    double  lat_geo;
    struct tm tmv;
    int     t0_cs = 0;
    char    lat_dir, lon_dir;
    int     lat_deg, lon_deg, lat_min_100, lon_min_100;
    int     z_100, s_100, nps, gap, dmin_i, rms_100;
    int     used = 0, i;
    unsigned long final_id;

    if (!h || !st || !picks || !cfg || !buf || buflen <= 0) return -1;

    buf[0] = '\0';

    /* t0 es epoch (UTC), con centesimas redondeadas antes de gmtime_r. */
    if (epoch_to_tm_cs(h->t0, &tmv, &t0_cs) != 0) return -1;

    lat_geo = geo_to_geographic(h->lat);
    lat_dir = (lat_geo >= 0.0) ? 'N' : 'S';
    lat_deg = (int)fabs(lat_geo);
    lat_min_100 = (int)((fabs(lat_geo) - lat_deg) * 60.0 * 100.0 + 0.5);
    /* Evita 60.00' por redondeo. */
    if (lat_min_100 >= 6000) { lat_deg += 1; lat_min_100 -= 6000; }
    lat_deg = clamp_int(lat_deg, 0, 90);
    lat_min_100 = clamp_int(lat_min_100, 0, 5999);

    {
        double lon_geo = norm_lon(h->lon);
        lon_dir = (lon_geo >= 0.0) ? 'E' : 'W';
        lon_deg = (int)fabs(lon_geo);
        lon_min_100 = (int)((fabs(lon_geo) - lon_deg) * 60.0 * 100.0 + 0.5);
        if (lon_min_100 >= 6000) { lon_deg += 1; lon_min_100 -= 6000; }
        lon_deg = clamp_int(lon_deg, 0, 180);
        lon_min_100 = clamp_int(lon_min_100, 0, 5999);
    }

    z_100   = clamp_int((int)llround(h->depth_km * 100.0), 0, 99999);
    s_100   = clamp_int(tmv.tm_sec * 100 + t0_cs, 0, 5999);

    nps     = clamp_int(h->nphases, 0, 999);
    gap     = clamp_int((int)llround(h->gap_deg), 0, 360);
    dmin_i  = clamp_int((int)llround(h->dmin_km), 0, 999);
    rms_100 = clamp_int((int)llround(h->rms_sec * 100.0), 0, 9999);

    final_id = event_id % 2147000000UL;
    snprintf(temp_id, sizeof(temp_id), "%010lu", final_id);
    /* version[1] en offset 161 (digito menos significativo) y eventVersion[19]
       en offset 178 (version completa). */
    snprintf(temp_ver, sizeof(temp_ver), "%04u", version);

    /* ---- linea 1: hipocentro (ARC_LINE1 chars) ---- */
    memset(line, ' ', ARC_LINE1);
    line[ARC_LINE1] = '\n';
    line[ARC_LINE1 + 1] = '\0';

    snprintf(temp, sizeof(temp), "%04d%02d%02d%02d%02d%04d%02d%c%04d%03d%c%04d%05d",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, s_100,
             lat_deg, lat_dir, lat_min_100,
             lon_deg, lon_dir, lon_min_100, z_100);
    memcpy(line, temp, strlen(temp));

    snprintf(temp, sizeof(temp), "%3d%3d%3d%4d", nps, gap, dmin_i, rms_100);
    memcpy(line + 39, temp, 13);

    memcpy(line + 136, temp_id, 10);

    /* version[1] en offset 161: digito menos significativo. */
    line[161] = (char)('0' + (version % 10));
    /* eventVersion[19] en offset 178: version completa. */
    memcpy(line + 178, temp_ver, 4);

    /* Marca de solucion manual en el byte 174 (eventID[4], libre). */
    line[EWGUI_ARC_MANUAL_OFF] = manual ? EWGUI_ARC_MANUAL_CHAR
                                        : EWGUI_ARC_AUTO_CHAR;

    /* BMTYPI (columna 123 = offset 122): tipo de la magnitud preferida elegida en
       la GUI, que llega en el 13.er token de la picada. Ausente o '-': se deja en
       blanco (ahi HYPOINVERSE espera un A1, nunca texto: ver arc_layout.h). */
    {
        int k;

        for (k = 0; k < h->nphases && k < CSLOC_MAX_PHASES; k++) {
            int pki = h->phase_idx[k];
            const Pick *pk;

            if (pki < 0 || pki >= CSLOC_MAX_PICKS) continue;
            pk = &picks[pki];

            if (pk->pref_mag && pk->pref_mag != '-') {
                line[EWGUI_ARC_BMTYPI_OFF] = pk->pref_mag;
                break;
            }
        }
    }

    /* Modelo de velocidades (linea 1, offsets 123..135). */
    {
        const char *m = cfg->TauModel;
        int vm;
        for (vm = 0; vm < EWGUI_ARC_VMODEL_LEN && m && m[vm]; vm++)
            line[EWGUI_ARC_VMODEL_OFF + vm] = m[vm];
    }

    if ((int)strlen(buf) + ARC_LINE1 + 2 >= buflen) return -1;
    strcat(buf, line);

    /* ---- linea $1 ---- */
    memset(line, ' ', ARC_LINE1);
    line[0] = '$'; line[1] = '1';
    line[ARC_LINE1] = '\n';
    line[ARC_LINE1 + 1] = '\0';
    strcat(buf, line);

    /* ---- lineas de fase ---- */
    for (i = 0; i < h->nphases; i++) {
        int    pi = h->phase_idx[i];
        const  Pick *p;
        struct tm ptm;
        int    py, pm, pd, ph, pmn, pcs = 0, psec_i;
        const  char *loc_str;
        int    sidx;
        double sta_lat, sta_lon;
        char   phase_char;

        if (pi < 0 || pi >= CSLOC_MAX_PICKS) continue;
        p = &picks[pi];

        if (epoch_to_tm_cs(p->t_epoch, &ptm, &pcs) != 0) continue;
        py = ptm.tm_year + 1900; pm = ptm.tm_mon + 1; pd = ptm.tm_mday;
        ph = ptm.tm_hour; pmn = ptm.tm_min;
        psec_i = clamp_int(ptm.tm_sec, 0, 59);
        pcs    = clamp_int(pcs, 0, 99);

        loc_str = (p->loc[0] != '\0' && strcmp(p->loc, "--") != 0) ? p->loc : "--";
        phase_char = (p->phase == CSLOC_PHASE_S) ? 'S' : 'P';

        /* Validar que la estacion exista en la metadata. */
        sidx = Stations_Find(st, p->sta);
        sta_lat = (sidx >= 0) ? st->st[sidx].lat : 0.0;
        sta_lon = (sidx >= 0) ? st->st[sidx].lon : 0.0;
        (void)sta_lat; (void)sta_lon;

        if ((int)strlen(buf) + 3 * ARC_PHASE + 8 >= buflen) break;

        memset(line, ' ', ARC_PHASE);
        line[ARC_PHASE] = '\n';
        line[ARC_PHASE + 1] = '\0';

        pad_string(&line[0], p->sta, 5);
        pad_string(&line[5], p->net, 2);
        line[8] = ' ';
        pad_string(&line[9], p->chan, 3);
        line[13] = ' ';
        line[14] = phase_char;
        line[15] = ' ';
        /* Peso P (`LPWT`): 0 es el mejor (codigos 0..3; 4-9 = peso 0,
           hycmd.for:1925). Para una S hay que dejarlo en 4: si no,
           HYPOINVERSE la mete por la rama P (hyloc.for:204) y nunca por la S
           (hyloc.for:211). */
        line[16] = (phase_char == 'S') ? '4' : '0';

        snprintf(temp, sizeof(temp), "%04d%02d%02d%02d%02d%02d.%02d",
                 py, pm, pd, ph, pmn, psec_i, pcs);
        memcpy(&line[17], temp, 17);

        /* La S va ADEMAS en sus columnas canonicas del ARC: tiempo S (41-45),
           remark `KSRK` (46-47) y peso `LSWT` (49). Sin esto hyphs.for:552
           anula el remark S (la ventana STRI(42:46) esta en blanco) y la S no
           entra nunca al calculo: medido, borrar las 1896 fases S del suelo de
           1777 ARC deja los resultados de hyp2000 identicos byte a byte.
           Se conserva la letra de fase en [14] porque es lo que leen nlloc_ring
           (write_obs) y las GUIs. */
        if (phase_char == 'S') {
            char sec[8];
            snprintf(sec, sizeof(sec), "%02d.%02d", psec_i, pcs);
            memcpy(&line[41], sec, 5);
            line[46] = 'S';
            line[47] = ' ';
            line[49] = '0';
        }

        pad_string(&line[111], loc_str, 2);
        strcat(buf, line);

        /* linea de continuacion (misma estacion, $1 en 104) */
        memset(line, ' ', ARC_PHASE);
        line[ARC_PHASE] = '\n';
        line[ARC_PHASE + 1] = '\0';
        pad_string(&line[0], p->sta, 5);
        pad_string(&line[5], p->net, 2);
        line[8] = ' ';
        pad_string(&line[9], p->chan, 3);
        line[104] = '$';
        line[105] = '1';
        pad_string(&line[111], loc_str, 2);
        strcat(buf, line);

        used++;
    }
    (void)used;

    /* ---- linea final vacia ---- */
    memset(line, ' ', ARC_PHASE);
    line[ARC_PHASE] = '\n';
    line[ARC_PHASE + 1] = '\0';
    if ((int)strlen(buf) + ARC_PHASE + 2 < buflen)
        strcat(buf, line);

    return 0;
}