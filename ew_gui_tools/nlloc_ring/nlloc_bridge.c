/******************************************************************************
 * nlloc_bridge.c                                                             *
 *                                                                            *
 * Puente aislado entre estructuras en memoria de NonLinLoc (GridLib.h /      *
 * phaseloclist.h) y el builder canonico TYPE_HYP2000ARC del proyecto.        *
 *                                                                            *
 * Evita depender de WriteHypoInverseArchive() de NLLoc, que descarta fases S *
 * sin P en la misma estacion, empaqueta P+S en una sola linea P (perdiendo   *
 * el canal horizontal y los residuales S en csnhypodbp_parse_solution) y     *
 * formatea segundos < 10 s con espacios en la cabecera.                      *
 ******************************************************************************/
#include "nlloc_bridge.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "GridLib.h"
#include "phaseloclist.h"
#include "../csnhypodbp/csnhypodbp_group.h"

extern int NLLoc(char *pid_main, char *fn_control_main,
                 char **param_line_array, int n_param_lines,
                 char **obs_line_array, int n_obs_lines,
                 int return_locations, int return_oct_tree_grid,
                 int return_scatter_sample, LocNode **ploc_list_head);

static void copy_trim(char *dst, size_t dst_cap, const char *src, size_t n)
{
    size_t i = 0, end;

    if (!dst || dst_cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (i < n && src[i] == ' ') i++;
    end = n;
    while (end > i && (src[end - 1] == ' ' || src[end - 1] == '\0')) end--;
    if (end <= i) return;
    if (end - i >= dst_cap) end = i + dst_cap - 1;
    memcpy(dst, src + i, end - i);
    dst[end - i] = '\0';
}

/* Rescata net, chan y loc de la linea (sta, phase) del ARC de entrada. */
static int find_in_scnl(const char *in, int in_len,
                        const char *sta_trim, char phase,
                        char *net, size_t netn,
                        char *chan, size_t chann,
                        char *loc, size_t locn)
{
    const char *p, *end;

    net[0] = '\0';
    chan[0] = '\0';
    loc[0] = '\0';
    if (!in || in_len <= 0 || !sta_trim || !sta_trim[0]) return 0;

    p = in;
    end = in + in_len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        int l = nl ? (int)(nl - p) : (int)(end - p);
        if (l >= 114 && p[0] != '$' && p[14] == phase) {
            char psta[8];
            copy_trim(psta, sizeof(psta), p, 5);
            if (strcmp(psta, sta_trim) == 0) {
                copy_trim(net,  netn,  p + 5,   2);
                copy_trim(chan, chann, p + 9,   3);
                copy_trim(loc,  locn,  p + 111, 2);
                return 1;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

static double ymdhm_sec_to_epoch(int year, int month, int day,
                                 int hour, int min, double sec)
{
    struct tm t;
    time_t base;

    if (year < 1900 || month < 1 || month > 12 || day < 1 || day > 31)
        return 0.0;
    memset(&t, 0, sizeof(t));
    t.tm_year = year - 1900;
    t.tm_mon  = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min  = min;
    t.tm_sec  = 0;
    base = timegm(&t);
    return (double)base + sec;
}

int nlloc_location_to_arc(const void *loc_ptr,
                          const char *arc_in, int in_len,
                          char *arc_out, size_t out_cap)
{
    const Location *loc = (const Location *)loc_ptr;
    const HypoDesc *h;
    CsnhypodbpSolution sol;
    int i;

    if (!loc || !loc->phypo || !arc_out || out_cap < 512) return -1;
    h = loc->phypo;

    if (strncmp(h->locStat, "ABORTED", 7) == 0 ||
        strncmp(h->locStat, "REJECTED", 8) == 0 ||
        strncmp(h->locStat, "IGNORED", 7) == 0)
        return -2;

    memset(&sol, 0, sizeof(sol));
    sol.otime = ymdhm_sec_to_epoch(h->year, h->month, h->day,
                                   h->hour, h->min, h->sec);
    if (sol.otime <= 0.0) return -1;

    sol.lat   = h->dlat;
    sol.lon   = h->dlong;
    sol.depth = h->depth;
    sol.nph   = h->nreadings;
    sol.gap   = (h->gap >= 0.0) ? (int)floor(h->gap + 0.5) : 0;
    if (sol.gap > 999) sol.gap = 999;
    sol.rms   = (isfinite(h->rms) && h->rms >= 0.0 && h->rms < 99.99)
                    ? h->rms : 99.99;

    for (i = 0; i < loc->narrivals && sol.npicks < CSNHYPODBP_MAX_PICKS; i++) {
        const ArrivalDesc *a = &loc->parrivals[i];
        CsnhypodbpPick *pk;
        char ph = 0;
        double tp;

        if (a->flag_ignore) continue;
        if (a->phase[0] == 'P' || a->phase[0] == 'p') ph = 'P';
        else if (a->phase[0] == 'S' || a->phase[0] == 's') ph = 'S';
        else continue;

        tp = ymdhm_sec_to_epoch(a->year, a->month, a->day,
                                a->hour, a->min, a->sec);
        if (tp <= 0.0) continue;

        pk = &sol.picks[sol.npicks];
        memset(pk, 0, sizeof(*pk));
        copy_trim(pk->sta, sizeof(pk->sta), a->label, strlen(a->label));
        if (!pk->sta[0]) continue;

        pk->phase  = ph;
        pk->t_pick = tp;
        pk->weight = (isfinite(a->weight) && a->weight >= 0.0) ? a->weight : 0.0;

        if (!find_in_scnl(arc_in, in_len, pk->sta, ph,
                          pk->net, sizeof(pk->net),
                          pk->chan, sizeof(pk->chan),
                          pk->loc, sizeof(pk->loc))) {
            copy_trim(pk->chan, sizeof(pk->chan), a->comp, strlen(a->comp));
            if (strcmp(pk->chan, "?") == 0) pk->chan[0] = '\0';
        }
        if (!pk->chan[0])
            snprintf(pk->chan, sizeof(pk->chan), "%s", (ph == 'S') ? "HHE" : "HHZ");

        if (pk->weight > 0.0 && isfinite(a->residual) &&
            a->residual > -9.99 && a->residual < 99.99) {
            pk->residual = a->residual;
        } else {
            pk->residual = NAN;
        }
        sol.npicks++;
    }

    if (sol.npicks <= 0) return -1;
    if (csnhypodbp_arc_build(&sol, 0, arc_out, out_cap) != 0) return -1;
    return (int)strlen(arc_out);
}

int nlloc_run_and_write_arc(const char *ctl_path,
                            const char *arc_in, int in_len,
                            const char *out_arc_path)
{
    LocNode *head = NULL;
    char *buf;
    int rc, len;
    FILE *fp;

    if (!ctl_path || !out_arc_path) return -1;
    rc = NLLoc("nlloc_ring", (char *)ctl_path,
               NULL, -1, NULL, -1,
               1, 0, 0, &head);
    if (rc != 0 || !head || !head->plocation) {
        if (head) freeLocList(head, 1);
        return -1;
    }

    buf = (char *)malloc(65536);
    if (!buf) {
        freeLocList(head, 1);
        return -1;
    }

    len = nlloc_location_to_arc(head->plocation, arc_in, in_len, buf, 65536);
    freeLocList(head, 1);
    if (len <= 0) {
        free(buf);
        return (len < 0) ? len : -1;
    }

    fp = fopen(out_arc_path, "w");
    if (!fp) {
        free(buf);
        return -1;
    }
    if (fwrite(buf, 1, (size_t)len, fp) != (size_t)len) {
        fclose(fp);
        free(buf);
        return -1;
    }
    fclose(fp);
    free(buf);
    return 0;
}
