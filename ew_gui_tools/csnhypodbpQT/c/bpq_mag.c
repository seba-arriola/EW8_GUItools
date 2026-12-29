/*
 * bpq_mag.c - Magnitudes (fase 6): csnmags con el trace de trazas en memoria.
 *
 * No reimplementa nada: `csnhypodbp_mag_run` (nucleo puro del modulo GTK)
 * escribe hypos.jsonl + trace, corre `csnmags --out` con las ventanas y puertas
 * del MagConfigFile y devuelve las cuatro magnitudes.
 *
 * Cuando el usuario activa un override de puerta de distancia (dist[deg]) o
 * `MagConfigFile` apunta a un archivo distinto de `csnmags.d`, se prepara un
 * directorio `EW_PARAMS` temporal con symlinks al resto de archivos y un
 * `csnmags.d` derivado con las puertas efectivas, sin modificar `../csnhypodbp/`.
 */
#include "bpq_capi.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Prepara un EW_PARAMS temporal si hay overrides de puerta o MagConfigFile
 * distinto de csnmags.d. Devuelve 1 si creo `ov_dir`, 0 si basta usar `ewp`. */
int bpq_mag_prepare_params(const BpqConfig *cfg, const BpqMagGate *gates,
                           const char *ewp, char *ov_dir, size_t ov_dir_n)
{
    int need = 0, k;
    char tmpl[] = "/tmp/bpq_ewp_XXXXXX";
    char src_cfg[1024] = "", dst_cfg[1024] = "";
    DIR *dir;
    struct dirent *de;
    FILE *fi, *fo;

    if (ov_dir && ov_dir_n) ov_dir[0] = '\0';
    if (!cfg || !ewp || !ewp[0] || !ov_dir || ov_dir_n < sizeof(tmpl))
        return 0;

    if (gates) {
        for (k = 0; k < BPQ_MAG_KINDS; k++)
            if (gates[k].on) { need = 1; break; }
    }
    if (cfg->mag_config_file[0] &&
        strcmp(cfg->mag_config_file, "csnmags.d") != 0)
        need = 1;
    if (!need) return 0;

    /* Resolver ruta origen del MagConfigFile. */
    if (cfg->mag_config_file[0]) {
        if (cfg->mag_config_file[0] == '/' ||
            access(cfg->mag_config_file, R_OK) == 0) {
            snprintf(src_cfg, sizeof(src_cfg), "%s", cfg->mag_config_file);
        } else {
            snprintf(src_cfg, sizeof(src_cfg), "%s/%s",
                     ewp, cfg->mag_config_file);
        }
    }
    if (!src_cfg[0] || access(src_cfg, R_OK) != 0)
        snprintf(src_cfg, sizeof(src_cfg), "%s/csnmags.d", ewp);

    fi = fopen(src_cfg, "r");
    if (!fi) return 0;

    if (!mkdtemp(tmpl)) {
        fclose(fi);
        return 0;
    }

    /* Enlazar el resto de archivos de EW_PARAMS (StaFile, .hyp, .crh, etc.).
     * Canonicalizar `ewp` con realpath para que rutas relativas (".",
     * "run_working_v8/params") no creen enlaces rotos dentro de /tmp. */
    {
        char abs_ewp[1024];
        const char *base_ewp = realpath(ewp, abs_ewp) ? abs_ewp : ewp;

        dir = opendir(base_ewp);
        if (dir) {
            while ((de = readdir(dir)) != NULL) {
                char target[1024], linkp[1024];
                int wt, wl;
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                if (strcmp(de->d_name, "csnmags.d") == 0) continue;
                wt = snprintf(target, sizeof(target), "%s/%s", base_ewp, de->d_name);
                wl = snprintf(linkp, sizeof(linkp), "%s/%s", tmpl, de->d_name);
                if (wt > 0 && (size_t)wt < sizeof(target) &&
                    wl > 0 && (size_t)wl < sizeof(linkp))
                    (void)symlink(target, linkp);
            }
            closedir(dir);
        }
    }

    snprintf(dst_cfg, sizeof(dst_cfg), "%s/csnmags.d", tmpl);
    fo = fopen(dst_cfg, "w");
    if (!fo) {
        fclose(fi);
        /* Limpiar links creados */
        dir = opendir(tmpl);
        if (dir) {
            while ((de = readdir(dir)) != NULL) {
                char p[1024];
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                snprintf(p, sizeof(p), "%s/%s", tmpl, de->d_name);
                (void)unlink(p);
            }
            closedir(dir);
        }
        (void)rmdir(tmpl);
        return 0;
    }

    /* Copiar csnmags.d base y anexar los overrides de puerta activos al final. */
    {
        char line[1024];
        while (fgets(line, sizeof(line), fi))
            fputs(line, fo);
    }
    fclose(fi);

    if (gates) {
        fprintf(fo, "\n# Overrides de puerta desde csnhypodbpQT\n");
        if (gates[0].on) {
            fprintf(fo, "Ml_MinDelta %.4f\n", gates[0].min_deg);
            fprintf(fo, "Ml_MaxDelta %.4f\n", gates[0].max_deg);
            if (gates[0].max_deg > 0.0)
                fprintf(fo, "Ml_MaxDist %.2f\n", gates[0].max_deg * 111.195);
        }
        if (gates[1].on) {
            fprintf(fo, "Mwp_MinDelta %.4f\n", gates[1].min_deg);
            fprintf(fo, "Mwp_MaxDelta %.4f\n", gates[1].max_deg);
        }
        if (gates[2].on) {
            fprintf(fo, "Mb_MinDelta %.4f\n", gates[2].min_deg);
            fprintf(fo, "Mb_MaxDelta %.4f\n", gates[2].max_deg);
        }
        if (gates[3].on) {
            fprintf(fo, "Ms_MinDelta %.4f\n", gates[3].min_deg);
            fprintf(fo, "Ms_MaxDelta %.4f\n", gates[3].max_deg);
        }
    }
    fclose(fo);

    snprintf(ov_dir, ov_dir_n, "%s", tmpl);
    return 1;
}

void bpq_mag_cleanup_params(const char *ov_dir)
{
    DIR *dir;
    struct dirent *de;

    if (!ov_dir || !ov_dir[0]) return;
    dir = opendir(ov_dir);
    if (dir) {
        while ((de = readdir(dir)) != NULL) {
            char p[1024];
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                continue;
            snprintf(p, sizeof(p), "%s/%s", ov_dir, de->d_name);
            (void)unlink(p);
        }
        closedir(dir);
    }
    (void)rmdir(ov_dir);
}

int bpq_mag_run_gates(const BpqConfig *cfg, const CsnhypodbpSolution *base,
                      const CsnhypodbpTrace *trace, int ntr,
                      const CsnhypodbpMagOvrRow *ovr, int novr,
                      unsigned kind_mask, const BpqMagGate *gates,
                      CsnhypodbpMagOut *out, char *err, size_t errn)
{
    const char *ewp, *ewh, *ewv, *use_ewp;
    char ov_dir[256] = "";
    int made_ov = 0, rc;

    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (err && errn) err[0] = '\0';

    if (!cfg || !base) {
        if (err && errn) snprintf(err, errn, "magnitudes: falta la solucion");
        return 0;
    }
    if (!trace || ntr <= 0) {
        if (err && errn) snprintf(err, errn, "magnitudes: no hay trazas para csnmags");
        return 0;
    }

    ewp = getenv("EW_PARAMS");
    ewh = getenv("EW_HOME");
    ewv = getenv("EW_VERSION");
    if (!ewp || !ewh || !ewv) {
        if (err && errn)
            snprintf(err, errn, "magnitudes: faltan EW_PARAMS/EW_HOME/EW_VERSION");
        return 0;
    }

    made_ov = bpq_mag_prepare_params(cfg, gates, ewp, ov_dir, sizeof(ov_dir));
    use_ewp = made_ov ? ov_dir : ewp;
    rc = csnhypodbp_mag_run(use_ewp, ewh, ewv, NULL, base, trace, ntr,
                            ovr, novr, kind_mask,
                            out, err, errn);
    if (made_ov) bpq_mag_cleanup_params(ov_dir);
    return rc == 0 ? 1 : 0;
}

int bpq_mag_run(const BpqConfig *cfg, const CsnhypodbpSolution *base,
                const CsnhypodbpTrace *trace, int ntr,
                const CsnhypodbpMagOvrRow *ovr, int novr, unsigned kind_mask,
                CsnhypodbpMagOut *out, char *err, size_t errn)
{
    return bpq_mag_run_gates(cfg, base, trace, ntr, ovr, novr, kind_mask,
                             NULL, out, err, errn);
}

int bpq_mag_result_ok(const CsnhypodbpMagOut *mag)
{
    return bpq_mag_result_ok_mask(mag, 0u);
}

int bpq_mag_result_ok_mask(const CsnhypodbpMagOut *mag, unsigned kind_mask)
{
    return csnhypodbp_mag_result_ok(mag, kind_mask) ? 1 : 0;
}
