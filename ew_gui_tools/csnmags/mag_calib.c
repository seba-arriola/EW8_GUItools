#include "csnmags.h"

#include <string.h>

/*
 * mag_calib.c - Regionalización de la calibración de magnitudes.
 *
 * `calib_map.txt` declara regiones (bbox) y las tablas que las caracterizan:
 *   <nombre> <latmin> <latmax> <lonmin> <lonmax> <loga0> <q> <stacorr>
 * Los ficheros son rutas relativas al directorio de trabajo ($EW_PARAMS).
 * Las tablas por defecto se cargan de Ml_LogA0Default y Mb_QTable.
 */

static void load_reg_stacorr(RegionCalib *r)
{
    FILE *f;
    char line[256];
    r->n_sc = 0;
    if (!r->stacorr[0] || strcmp(r->stacorr, "-") == 0) return;
    f = fopen(r->stacorr, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char sta[32];
        double cml, cmb, cms, cmwp = 0.0;
        int nf;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (r->n_sc >= MAG_MAX_STA) break;
        nf = sscanf(line, "%31s %lf %lf %lf %lf", sta, &cml, &cmb, &cms, &cmwp);
        if (nf < 4) continue;
        if (nf < 5) cmwp = 0.0;
        snprintf(r->sc[r->n_sc].sta, sizeof(r->sc[0].sta), "%.*s",
                 (int)(sizeof(r->sc[0].sta) - 1), sta);
        r->sc[r->n_sc].cml  = cml;
        r->sc[r->n_sc].cmb  = cmb;
        r->sc[r->n_sc].cms  = cms;
        r->sc[r->n_sc].cmwp = cmwp;
        r->n_sc++;
    }
    fclose(f);
}

int mag_calib_load(const MagConfig *cfg, MagCalib *c)
{
    char  line[512];
    FILE *f;

    memset(c, 0, sizeof(*c));

    /* Tablas globales explícitas desde configuración */
    if (cfg->ml_loga0_table[0])
        tab1d_load(cfg->ml_loga0_table, &c->loga0_global);
    if (cfg->mb_q_table[0]) {
        if (tab2d_load(cfg->mb_q_table, &c->q_global2d) < 0)
            tab1d_load(cfg->mb_q_table, &c->q_global);
    }

    if (!cfg->calib_file[0]) return 0;
    f = fopen(cfg->calib_file, "r");
    if (!f) return 0;

    while (fgets(line, sizeof(line), f)) {
        RegionCalib *r;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (c->n_reg >= 32) break;
        r = &c->regs[c->n_reg];
        memset(r, 0, sizeof(*r));
        if (sscanf(line, "%63s %lf %lf %lf %lf %255s %255s %255s",
                   r->name, &r->latmin, &r->latmax, &r->lonmin, &r->lonmax,
                   r->loga0, r->qtab, r->stacorr) < 5) continue;
        if (r->loga0[0] && strcmp(r->loga0, "-") != 0)
            tab1d_load(r->loga0, &r->loga0_tab);
        if (r->qtab[0] && strcmp(r->qtab, "-") != 0) {
            if (tab2d_load(r->qtab, &r->q_tab2d) < 0)
                tab1d_load(r->qtab, &r->q_tab);
        }
        load_reg_stacorr(r);
        c->n_reg++;
    }
    fclose(f);
    return 0;
}

const RegStaCorr *mag_calib_stacorr(const RegionCalib *rc, const char *sta)
{
    int i;
    if (!rc || !sta || !sta[0]) return NULL;
    for (i = 0; i < rc->n_sc; i++) {
        if (strcmp(rc->sc[i].sta, sta) == 0) return &rc->sc[i];
    }
    return NULL;
}

const RegionCalib *mag_calib_for(const MagCalib *c, double lat, double lon)
{
    int i;
    if (!c) return NULL;
    for (i = 0; i < c->n_reg; i++) {
        const RegionCalib *r = &c->regs[i];
        if (lat >= r->latmin && lat <= r->latmax &&
            lon >= r->lonmin && lon <= r->lonmax)
            return r;
    }
    return NULL;
}

void mag_calib_free(MagCalib *c)
{
    if (c) memset(c, 0, sizeof(*c));
}
