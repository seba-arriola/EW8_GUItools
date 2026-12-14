#include "csnwphase.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * Orquestación de una corrida. Se genera un `run.sh` POSIX AUDITABLE dentro del
 * run dir (lo que el usuario ve en la GUI es exactamente lo que se ejecuta) y
 * su salida completa se acumula en `run.log`.
 *
 * Replica los pasos de `prepare_wp.csh` + `RUNA3r.csh` (NO se usan los .csh:
 * ni csh ni python2 son necesarios) y salta `extract.csh`/rdseed porque
 * DATA_org ya se llena desde el SDS/store.
 *
 * Dos desviaciones deliberadas de `RUNA3r.csh`:
 *   - el screening es UNA sola ejecucion con `-th` y `-nr` juntos (el usuario
 *     pidio un unico valor de RMS y una sola corrida), en vez de tres pasadas
 *     `-th 5 3 1` encadenadas mas una `-nr`;
 *   - el grid search del centroide replica el `--xyz` de `wp_grid_search.py`
 *     (3D lat/lon/prof) llamando a `wpinversion_gs` con `-dz`/`-minz` y
 *     nombrando su salida `grid_search_xyz_out`, mas una pasada xy fina que
 *     deja `xy_WCMTSOLUTION` (el archivo que este modulo prefiere al parsear).
 */

/* El `mkdir -p` vive en csnwphase_mkdir_p() (prep.c): lo comparten el run dir y
 * DATA_org. */

/* ------------------------------------------------------------------ */
/* Llenado de DATA_org desde el SDS/store                              */
/* ------------------------------------------------------------------ */

/* Tope duro de sanidad (3 h a 1000 sps) contra cabeceras corruptas; el buffer
 * de conversión a float32 crece dinámicamente en heap según la ventana real. */
#define CSNWPHASE_HARD_MAX_SAMPLES 10800000L

static void clean_dir_files(const char *dirpath)
{
    DIR *d = opendir(dirpath);
    struct dirent *de;
    char p[2400];
    struct stat st;

    if (!d)
        return;
    while ((de = readdir(d)) != NULL) {
        int wn;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        wn = snprintf(p, sizeof(p), "%s/%s", dirpath, de->d_name);
        if (wn > 0 && (size_t)wn < sizeof(p) &&
            lstat(p, &st) == 0 && !S_ISDIR(st.st_mode))
            unlink(p);
    }
    closedir(d);
}

static void clean_rundir_for_prep(const char *rundir)
{
    static const char *subdirs[] = {
        "DATA_org", "DATA", "LOG", "SYNTH", "gs_SYNTH"
    };
    static const char *stale[] = {
        "WCMTSOLUTION", "WCMTSOLUTION.noth", "WCMTSOLUTION.screen",
        "xy_WCMTSOLUTION", "xyz_WCMTSOLUTION", "ts_WCMTSOLUTION",
        "_tmp_CMTSOLUTION.xyz", "o_wpinversion", "o_wpinv", "o_wpinv.screen",
        "p_wpinversion", "p_wpinversion.noth", "p_wpinversion.screen",
        "i_wpinversion", "coeffs_rec_lut", "pz_fil_list", "scr_dat_fil_list",
        "dec_bp_dat_fil_list", "grid_search_ts_out", "grid_search_xy_out",
        "grid_search_xyz_out", "fort.15.noth", "fort.15.screen",
        "wphase.json", "full_output.txt", "run.log"
    };
    char p[2048];
    size_t i;

    if (!rundir || !rundir[0])
        return;
    for (i = 0; i < sizeof(subdirs) / sizeof(subdirs[0]); i++) {
        snprintf(p, sizeof(p), "%s/%s", rundir, subdirs[i]);
        clean_dir_files(p);
    }
    for (i = 0; i < sizeof(stale) / sizeof(stale[0]); i++) {
        snprintf(p, sizeof(p), "%s/%s", rundir, stale[i]);
        unlink(p);
    }
}

/* 1 si existe un .pz específico para `loc` (p. ej. LCO_HHZ_IU_10.pz). */
static int has_loc_specific_pz(const CsnwphaseCfg *cfg, const char *net,
                               const char *sta, const char *chan,
                               const char *loc)
{
    const char *p;
    char base[256], loc_name[300], full[1024];
    const char *ext;
    size_t len = 0;

    if (!loc || !loc[0] || strcmp(loc, "--") == 0)
        return 0;
    if (strstr(cfg->resp_pattern, "%L"))
        return 1;

    base[0] = '\0';
    for (p = cfg->resp_pattern; *p && len + 1 < sizeof(base); ) {
        const char *rep = NULL;
        if (*p == '%' && p[1]) {
            switch (p[1]) {
            case 'S': rep = sta; break;
            case 'C': rep = chan; break;
            case 'N': rep = net; break;
            default: break;
            }
            if (rep) {
                len += (size_t)snprintf(base + len, sizeof(base) - len, "%s", rep);
                p += 2;
                continue;
            }
        }
        base[len++] = *p++;
        base[len] = '\0';
    }
    ext = strrchr(base, '.');
    if (ext)
        snprintf(loc_name, sizeof(loc_name), "%.*s_%s%s",
                 (int)(ext - base), base, loc, ext);
    else
        snprintf(loc_name, sizeof(loc_name), "%s_%s", base, loc);
    snprintf(full, sizeof(full), "%s/%s", cfg->resp_dir, loc_name);
    return access(full, R_OK) == 0;
}

int csnwphase_input_prep(const CsnwphaseCfg *cfg, const CsnwphaseInput *in,
                         const char *rundir, int *n_sta_out, int *n_traces_out,
                         char *err, size_t errlen)
{
    CsnwphaseStation stas[512];
    CsnwphaseWave w;
    char dir[1024], path[2048];
    float *buf = NULL;
    long buf_cap = 0;
    double t0, t1;
    int nsta, i, ntrace = 0, npz_missing = 0;

    if (err && errlen)
        err[0] = '\0';
    if (n_sta_out)
        *n_sta_out = 0;
    if (n_traces_out)
        *n_traces_out = 0;

    if (!cfg || !in || !rundir || !rundir[0]) {
        if (err && errlen)
            snprintf(err, errlen, "argumentos invalidos");
        return -1;
    }

    if (in->origin_epoch <= 0.0) {
        if (err && errlen)
            snprintf(err, errlen, "falta el tiempo de origen en epoch");
        return -1;
    }
    t0 = in->origin_epoch;

    /* Validar guarda GFDIR y parámetros ANTES de limpiar o crear directorios. */
    if (csnwphase_gfdir_guard(cfg, rundir, err, errlen) != 0)
        return -1;

    clean_rundir_for_prep(rundir);

    snprintf(dir, sizeof(dir), "%s/DATA_org", rundir);
    if (csnwphase_mkdir_p(dir) != 0) {
        if (err && errlen)
            snprintf(err, errlen, "no se pudo crear %s", dir);
        return -1;
    }

    /* i_master + CMTSOLUTION (contrato del motor). */
    if (csnwphase_prep_write(cfg, in, rundir, err, errlen) != 0)
        return -1;

    nsta = csnwphase_sta_select(cfg, in->latitude, in->longitude, cfg->dmin_deg,
                                cfg->dmax_deg, stas, 512);
    if (nsta < 0) {
        if (err && errlen)
            snprintf(err, errlen, "no se pudo leer StaFile %s", cfg->sta_file);
        return -1;
    }

    if (csnwphase_wave_open(&w, cfg) != 0) {
        if (err && errlen)
            snprintf(err, errlen, "sin fuentes de ondas (store/SDS)");
        return -1;
    }

    t1 = t0 + (double)cfg->win_post_sec;

    for (i = 0; i < nsta; i++) {
        char chans[3][16];
        int nch = 0, c, prev;
        int sens_conflict = 0;
        const char *loc_tag = stas[i].loc[0] ? stas[i].loc : "--";

        for (prev = 0; prev < i; prev++) {
            if (strcmp(stas[prev].net, stas[i].net) == 0 &&
                strcmp(stas[prev].sta, stas[i].sta) == 0 &&
                strcmp(stas[prev].chan, stas[i].chan) == 0 &&
                stas[prev].sens > 0.0 && stas[i].sens > 0.0 &&
                fabs(stas[i].sens - stas[prev].sens) >
                    0.05 * fabs(stas[prev].sens)) {
                sens_conflict = 1;
                break;
            }
        }

        csnwphase_chan_variants(stas[i].chan, chans, &nch);
        for (c = 0; c < nch; c++) {
            CsnwphaseTrace tr;
            CsnwphaseSAC sac;
            long k;
            int rc;

            /* Si StaFile declara dos locations (00/10) con distinta ganancia y
             * no existe .pz específico para esta location secundaria, no
             * aplicamos el .pz genérico de la primaria (evita error de ×3). */
            if (sens_conflict &&
                !has_loc_specific_pz(cfg, stas[i].net, stas[i].sta, chans[c],
                                     stas[i].loc)) {
                if (c == 0)
                    fprintf(stderr,
                            "csnwphase: aviso: se omite %s.%s.%s.%s (sens=%.3e "
                            "difiere de location primaria y no hay .pz propio)\n",
                            stas[i].net, stas[i].sta, stas[i].loc, chans[c],
                            stas[i].sens);
                continue;
            }

            rc = csnwphase_wave_get(&w, stas[i].net, stas[i].sta, chans[c],
                                    stas[i].loc, t0 - (double)cfg->win_pre_sec,
                                    t1, &tr);
            if (rc <= 0)
                continue;
            if (tr.n <= 0 || tr.n > CSNWPHASE_HARD_MAX_SAMPLES) {
                fprintf(stderr,
                        "csnwphase: aviso: traza %s.%s.%s.%s descartada por n=%ld\n",
                        stas[i].net, stas[i].sta, loc_tag, chans[c], tr.n);
                csnwphase_trace_free(&tr);
                continue;
            }
            if (tr.n > buf_cap) {
                float *nb = realloc(buf, (size_t)tr.n * sizeof(float));

                if (!nb) {
                    csnwphase_trace_free(&tr);
                    free(buf);
                    csnwphase_wave_close(&w);
                    if (err && errlen)
                        snprintf(err, errlen, "sin memoria para traza (%ld muestras)",
                                 tr.n);
                    return -1;
                }
                buf = nb;
                buf_cap = tr.n;
            }

            for (k = 0; k < tr.n; k++)
                buf[k] = (float)tr.samples[k];

            memset(&sac, 0, sizeof(sac));
            snprintf(sac.sta, sizeof(sac.sta), "%s", stas[i].sta);
            snprintf(sac.net, sizeof(sac.net), "%s", stas[i].net);
            memcpy(sac.chan, chans[c], sizeof(sac.chan));
            sac.chan[sizeof(sac.chan) - 1] = '\0';
            snprintf(sac.loc, sizeof(sac.loc), "%s", stas[i].loc);
            sac.stla = stas[i].lat;
            sac.stlo = stas[i].lon;
            sac.stel_m = stas[i].elev_m;
            sac.evla = in->latitude;
            sac.evlo = in->longitude;
            sac.evdp_km = in->depth_km;
            sac.mag = in->magnitude;
            sac.rate = tr.samprate;
            sac.start_epoch = tr.t0;
            sac.origin_epoch = t0;
            sac.npts = tr.n;
            sac.data = buf;

            snprintf(path, sizeof(path), "%s/%s.%s.%s.%s.SAC", dir, stas[i].net,
                     stas[i].sta, loc_tag, chans[c]);
            if (csnwphase_sac_write(path, &sac) == 0) {
                char pz[1200];

                /* Respuesta del canal: el motor la busca en DATA_org y luego
                   la copia a DATA/ (prepare_wp.csh). Si falta el .pz, borramos
                   el .SAC para no dejar trazas sin respuesta ni contar falso. */
                if (csnwphase_pz_write(cfg, dir, stas[i].net, stas[i].sta,
                                       chans[c], stas[i].loc, pz,
                                       sizeof(pz)) != 0) {
                    fprintf(stderr,
                            "csnwphase: aviso: sin .pz para %s.%s.%s.%s\n",
                            stas[i].net, stas[i].sta, chans[c], loc_tag);
                    unlink(path);
                    npz_missing++;
                } else {
                    ntrace++;
                }
            }
            csnwphase_trace_free(&tr);
        }
    }

    free(buf);
    csnwphase_wave_close(&w);

    if (ntrace == 0) {
        if (err && errlen) {
            if (npz_missing > 0)
                snprintf(err, errlen,
                         "ondas leidas pero faltan respuestas .pz en %s (%d canales sin .pz)",
                         cfg->resp_dir, npz_missing);
            else
                snprintf(err, errlen,
                         "sin ondas para el evento (0 trazas; %d estaciones en [%g,%g] grados)",
                         nsta, cfg->dmin_deg, cfg->dmax_deg);
        }
        return -1;
    }

    if (n_sta_out)
        *n_sta_out = nsta;
    if (n_traces_out)
        *n_traces_out = ntrace;
    return 0;
}

/* ------------------------------------------------------------------ */
/* run.sh                                                             */
/* ------------------------------------------------------------------ */

int csnwphase_run_script(const CsnwphaseCfg *cfg, const char *rundir,
                         const char *script, double magnitude)
{
    /* ts2 del barrido de time-shift: derivado de la magnitud como el wrapper del
     * CSN, salvo que el .d lo fije (GsTsAuto 0 -> GsTsMax). La MISMA funcion que
     * anuncia la tabla: el valor mostrado y el del run.sh no pueden divergir. */
    double ts_max = csnwphase_ts_max_effective(cfg, magnitude);
    FILE *f = fopen(script, "w");

    if (!f)
        return -1;

    fprintf(f, "#!/bin/sh\n");
    fprintf(f, "# Generado por csnwphase: inversión de fase W (motor eost/wphase).\n");
    fprintf(f, "# Datos: DATA_org/*.SAC + DATA_org/SAC_PZs_*  ->  WCMTSOLUTION\n");
    fprintf(f, "set -e\n");
    fprintf(f, "# Cada paso deja su marca y su codigo en el log: un fallo del motor NUNCA\n");
    fprintf(f, "# queda mudo (antes solo se veia el `rc` del script, sin decir que paso).\n");
    fprintf(f, "# `set +e` dentro de `run` es imprescindible: si no, `set -e` mataria el\n");
    fprintf(f, "# script en la propia orden fallida y la marca no llegaria a escribirse.\n");
    fprintf(f, "n=0\n");
    fprintf(f, "run() { n=$((n+1)); echo \"##### paso $n: $* #####\"; set +e; \"$@\"; rc=$?; \\\n");
    fprintf(f, "        set -e; echo \"##### paso $n: rc=$rc #####\"; return $rc; }\n");
    fprintf(f, "# Para las ordenes que ESCRIBEN un fichero: el `>` va DENTRO del envoltorio,\n");
    fprintf(f, "# o el eco de la marca se colaria en el fichero y el motor leeria `#####`\n");
    fprintf(f, "# como si fuera una estacion (visto 2026-10-13 en pz_fil_list).\n");
    fprintf(f, "run_out() { out=$1; shift; n=$((n+1)); \\\n");
    fprintf(f, "        echo \"##### paso $n: $* > $out #####\"; set +e; \"$@\" >\"$out\"; rc=$?; \\\n");
    fprintf(f, "        set -e; echo \"##### paso $n: rc=$rc #####\"; return $rc; }\n");
    fprintf(f, "# `make_resp_lookup_table` del motor del CSN devuelve 1 SIEMPRE (incluso con\n");
    fprintf(f, "# una sola estacion o lista vacia) aunque la LUT salga completa: su script\n");
    fprintf(f, "# original no usa `set -e`. Se tolera ese 1 SOLO si la LUT quedo escrita y con\n");
    fprintf(f, "# contenido; si no, el fallo es real y aborta. (Medido 2026-10-13.)\n");
    fprintf(f, "lut() { n=$((n+1)); echo \"##### paso $n: $* #####\"; set +e; \"$@\"; rc=$?; set -e; \\\n");
    fprintf(f, "        if [ $rc -ne 0 ] && [ -s coeffs_rec_lut ]; then \\\n");
    fprintf(f, "          echo \"##### paso $n: aviso: el motor devolvio $rc con la LUT completa (se tolera) #####\"; \\\n");
    fprintf(f, "          rc=0; fi; \\\n");
    fprintf(f, "        echo \"##### paso $n: rc=$rc #####\"; return $rc; }\n");
    fprintf(f, "cd \"%s\"\n", rundir);
    fprintf(f, "export WPHASE_HOME='%s'\n", cfg->wphase_home);
    fprintf(f, "export GF_PATH='%s'\n", cfg->gf_dir);
    fprintf(f, "export LC_ALL=C\n");
    fprintf(f, "export PATH='%s':$PATH\n", cfg->wphase_bin);
    fprintf(f, "WBIN='%s'\n", cfg->wphase_bin);
    if (cfg->debug)
        fprintf(f, "set -x\n");
    fprintf(f, "\n");
    fprintf(f, "# Limpieza defensiva de salidas previas en el run dir (preserva DATA_org/i_master/CMTSOLUTION)\n");
    fprintf(f, "rm -rf DATA LOG SYNTH gs_SYNTH\n");
    fprintf(f, "rm -f WCMTSOLUTION WCMTSOLUTION.noth WCMTSOLUTION.screen \\\n");
    fprintf(f, "      xy_WCMTSOLUTION xyz_WCMTSOLUTION ts_WCMTSOLUTION _tmp_CMTSOLUTION.xyz \\\n");
    fprintf(f, "      o_wpinversion o_wpinv o_wpinv.screen p_wpinversion p_wpinversion.noth \\\n");
    fprintf(f, "      p_wpinversion.screen i_wpinversion coeffs_rec_lut pz_fil_list \\\n");
    fprintf(f, "      scr_dat_fil_list dec_bp_dat_fil_list grid_search_ts_out \\\n");
    fprintf(f, "      grid_search_xy_out grid_search_xyz_out fort.15.noth fort.15.screen\n");
    fprintf(f, "mkdir -p DATA LOG SYNTH\n");
    fprintf(f, "\n# 1. respuestas: se copian al directorio de trabajo del motor\n");
    fprintf(f, "cp -f DATA_org/SAC_PZs_* DATA/ 2>/dev/null || true\n");
    fprintf(f, "\n# 2. diezmado a 1 sps (trim_sac_files EXIGE delta == 1 s)\n");
    fprintf(f, "[ -x \"$WBIN/decim_one_sac_file_to_1sps\" ] || { echo \"ERROR: no existe $WBIN/decim_one_sac_file_to_1sps\"; exit 127; }\n");
    fprintf(f, "for f in DATA_org/*.SAC; do\n");
    fprintf(f, "  [ -e \"$f\" ] || continue\n");
    fprintf(f, "  \"$WBIN/decim_one_sac_file_to_1sps\" \"$f\" DATA/ || echo \"aviso: no se pudo diezmar $f\"\n");
    fprintf(f, "done\n");
    fprintf(f, "ls DATA/*.SAC >/dev/null 2>&1 || { echo \"ERROR: ninguna traza pudo diezmarse a 1 sps\"; exit 1; }\n");
    fprintf(f, "ls DATA/*.SAC > DATA/_sac_files_list\n");
    fprintf(f, "\n# 3. ventanas W (usa P_tt_JB de $WPHASE_HOME y DMIN/DMAX/WP_WIN de i_master)\n");
    fprintf(f, "run \"$WBIN/trim_sac_files\" i_master DATA/_sac_files_list scr_dat_fil_list -u\n");
    fprintf(f, "[ -s scr_dat_fil_list ] || { echo \"ERROR: 0 trazas tras trim_sac_files (revisa WinPre/WinPost para DMIN..DMAX)\"; exit 1; }\n");
    fprintf(f, "\n# 4. LUT de respuesta (id NET_STA_LOC_CHAN)\n");
    fprintf(f, "run_out pz_fil_list ls DATA/SAC_PZs*\n");
    fprintf(f, "lut \"$WBIN/make_resp_lookup_table\" pz_fil_list i_master coeffs_rec_lut\n");
    fprintf(f, "\n# 5. deconvolucion + filtrado de datos, y kernels de las GF\n");
    fprintf(f, "run \"$WBIN/rec_dec_filt\" coeffs_rec_lut i_master scr_dat_fil_list dec_bp_dat_fil_list\n");
    fprintf(f, "[ -s dec_bp_dat_fil_list ] || { echo \"ERROR: 0 trazas tras rec_dec_filt (verifica respuestas SAC_PZs)\"; exit 1; }\n");
    fprintf(f, "run \"$WBIN/prep_kernels\" scr_dat_fil_list l\n");
    fprintf(f, "run_out i_wpinversion cut -d' ' -f1 dec_bp_dat_fil_list\n");
    fprintf(f, "\n# 6. inversion base: screening de mediana (pre-screening)\n");
    fprintf(f, "run \"$WBIN/wpinversion\" -log LOG/wpinversion.noth.log -osyndir SYNTH \\\n");
    fprintf(f, "  -pdata fort.15.noth -med\n");
    fprintf(f, "[ -s o_wpinversion ] || { echo \"ERROR: 0 trazas tras inversion inicial (-med)\"; exit 1; }\n");
    fprintf(f, "cp -f o_wpinversion o_wpinv\n");
    fprintf(f, "cp -f WCMTSOLUTION WCMTSOLUTION.noth 2>/dev/null || true\n");
    fprintf(f, "cp -f p_wpinversion p_wpinversion.noth 2>/dev/null || true\n");
    fprintf(f, "\n# 7. screening: UNA sola ejecucion con -th y -nr juntos (el motor aplica\n");
    fprintf(f, "#    ambos en secuencia sobre la misma corrida: screen_rms y luego\n");
    fprintf(f, "#    screen_ratio, wpinversion.c:100-103). Antes eran cuatro corridas\n");
    fprintf(f, "#    encadenadas (tres -th 5 3 1 y una -nr) como en RUNA3r.csh:34-53.\n");
    fprintf(f, "#    El log final es LOG/wpinversion.log: es el que lee el parser como\n");
    fprintf(f, "#    ultimo recurso cuando no hay grid search.\n");
    fprintf(f, "run \"$WBIN/wpinversion\" -th %g -nr %g -ifil o_wpinversion \\\n",
            cfg->screen_th, cfg->screen_nr);
    fprintf(f, "  -ofil o_wpinv.screen -log LOG/wpinversion.log -osyndir SYNTH \\\n");
    fprintf(f, "  -pdata fort.15.screen -ocmtf WCMTSOLUTION.screen -old\n");
    fprintf(f, "cp -f o_wpinv.screen o_wpinversion\n");
    fprintf(f, "cp -f WCMTSOLUTION.screen WCMTSOLUTION 2>/dev/null || true\n");
    fprintf(f, "cp -f p_wpinversion.screen p_wpinversion 2>/dev/null || true\n");
    fprintf(f, "[ -s o_wpinversion ] || { echo \"ERROR: 0 trazas sobrevivieron al screening (-th/-nr)\"; exit 1; }\n");
    if (cfg->grid_search) {
        /* Dos pasadas, como el `--xyz` de wp_grid_search.py (python2, no se usa):
         *   1) 3D lat/lon/prof: la profundidad entra en la MISMA pasada xy con
         *      `-dz`/`-minz` (el binario no tiene flag de xyz propio) y su grilla
         *      sale por `-oxygsf grid_search_xyz_out`;
         *   2) xy fina (sin ts) sobre la solucion 3D + la referencia, que deja
         *      `grid_search_xy_out` y la solucion final `xy_WCMTSOLUTION`.
         * `xyz_WCMTSOLUTION` conserva la solucion 3D (el wrapper la borraba) para
         * que quede en la captura del log. */
        fprintf(f, "\n# 8. grid search 3D del centroide (wpinversion_gs; replica de --xyz)\n");
        fprintf(f, "mkdir -p gs_SYNTH\n");
        /* `-old` lee los parametros por traza de o_wpinversion (13 columnas:
         * az/gcarc/rms/p2p/avg/wgt, wpinversion_sub.c:2814-2904). Si el motor
         * escribio una lista corta el fallo seria opaco: se avisa antes. */
        if (cfg->gs_old)
            fprintf(f, "ncol=$(awk 'NF{print NF; exit}' o_wpinversion)\n"
                       "if [ \"${ncol:-0}\" -lt 13 ]; then \\\n"
                       "  echo \"##### ERROR: -old exige 13 columnas en o_wpinversion (hay ${ncol:-0}) #####\"; \\\n"
                       "  exit 1; fi\n");
        fprintf(f, "run \"$WBIN/wpinversion_gs\" -imas i_master -ifil o_wpinversion \\\n");
        fprintf(f, "  -icmtf %s -log LOG/gs_xyz_wpinversion.log -osyndir gs_SYNTH \\\n",
                cfg->cmtfile);
        fprintf(f, "  -ts %g %g %g -ts_Nit %d -otsgsf grid_search_ts_out \\\n",
                cfg->gs_ts_min, cfg->gs_ts_dt, ts_max, cfg->gs_ts_nit);
        fprintf(f, "  -xy_Nit %d -dx %g -Nx %d -Nopt %d -oxygsf grid_search_xyz_out \\\n",
                cfg->gs_xyz_nit, cfg->gs_xyz_dx, cfg->gs_xyz_nx, cfg->gs_xyz_nopt);
        fprintf(f, "  -dz %g -minz %g%s%s\n", cfg->gs_xyz_dz, cfg->gs_xyz_minz,
                cfg->gs_hdsafe ? " -hdsafe" : "", cfg->gs_old ? " -old" : "");
        fprintf(f, "cp -f xy_WCMTSOLUTION xyz_WCMTSOLUTION\n");
        fprintf(f, "\n# 9. pasada xy fina sobre la solucion 3D. El cmtfile que se le pasa\n");
        fprintf(f, "#    debe tener EXACTAMENTE 13 campos: get_cmtf del motor (flag==2)\n");
        fprintf(f, "#    cuenta 1 (PDE) + 6 (event name/time shift/half duration/latitude/\n");
        fprintf(f, "#    longitude/depth) + 6 (Mrr..Mtp) y aborta con `field(s) redundancy`\n");
        fprintf(f, "#    si alguno se repite (read_i_files.c:243-245). Por eso la base son\n");
        fprintf(f, "#    las 7 lineas del xyz, SIN los momentos, y el apendice son las 6\n");
        fprintf(f, "#    lineas de momentos de la referencia (L[7:], wp_grid_search.py:127).\n");
        fprintf(f, "#    La version anterior copiaba el xyz completo (con momentos) y apendaba\n");
        fprintf(f, "#    desde la linea 7: 20 campos (depth y los 6 momentos dos veces) y el\n");
        fprintf(f, "#    paso 10 fallaba en TODAS las corridas (medido 2026-10-16). Con <13\n");
        fprintf(f, "#    lineas la base queda en 7 campos y el motor degrada solo a flag==1\n");
        fprintf(f, "#    (`NO REF. SOL. USED`, read_i_files.c:99).\n");
        fprintf(f, "nref=$(wc -l < %s 2>/dev/null || echo 0)\n", cfg->cmtfile);
        fprintf(f, "head -n 7 xyz_WCMTSOLUTION > _tmp_CMTSOLUTION.xyz\n");
        fprintf(f, "if [ \"$nref\" -ge 13 ]; then tail -n +8 %s >> _tmp_CMTSOLUTION.xyz; fi\n",
                cfg->cmtfile);
        fprintf(f, "run \"$WBIN/wpinversion_gs\" -imas i_master -ifil o_wpinversion \\\n");
        fprintf(f, "  -icmtf _tmp_CMTSOLUTION.xyz -log LOG/gs_o_wpinversion.log -osyndir gs_SYNTH \\\n");
        fprintf(f, "  -nots -xy_Nit %d -dx %g -Nx %d -Nopt %d -oxygsf grid_search_xy_out%s%s\n",
                cfg->gs_xy_nit, cfg->gs_xy_dx, cfg->gs_xy_nx, cfg->gs_xy_nopt,
                cfg->gs_hdsafe ? " -hdsafe" : "", cfg->gs_old ? " -old" : "");
        fprintf(f, "rm -f _tmp_CMTSOLUTION.xyz\n");
    }
    fprintf(f, "\necho \"csnwphase run: OK\"\n");

    return fclose(f) == 0 ? 0 : -1;
}

int csnwphase_run(const CsnwphaseCfg *cfg, const char *rundir, int dry_run,
                  double magnitude, char *err, size_t errlen)
{
    char script[1024], cmd[1200], line[2048];
    FILE *log, *p;
    long total = 0;
    double remain = (double)cfg->timeout_sec;

    if (err && errlen)
        err[0] = '\0';
    if (!cfg || !rundir) {
        if (err && errlen)
            snprintf(err, errlen, "argumentos invalidos");
        return -1;
    }

    snprintf(script, sizeof(script), "%s/run.sh", rundir);
    if (csnwphase_run_script(cfg, rundir, script, magnitude) != 0) {
        if (err && errlen)
            snprintf(err, errlen, "no se pudo escribir %s", script);
        return -1;
    }

    snprintf(cmd, sizeof(cmd), "%s/run.log", rundir);
    log = fopen(cmd, "a");
    if (!log) {
        if (err && errlen)
            snprintf(err, errlen, "no se pudo abrir %s", cmd);
        return -1;
    }

    fprintf(log, "\n##### run.sh (%s) #####\n", dry_run ? "dry run" : "ejecucion");
    p = fopen(script, "r");
    if (p) {
        while (fgets(line, sizeof(line), p))
            fputs(line, log);
        fclose(p);
    }
    fprintf(log, "##### fin script run.sh #####\n");
    fflush(log);

    if (dry_run) {
        fprintf(log, "##### fin dry run #####\n");
        fclose(log);
        return 0;
    }

    /* timeout absoluto: en este entorno `timeout` está ensombrecido por
       SeisComP, así que se usa la ruta absoluta. */
    if (cfg->timeout_sec > 0)
        snprintf(cmd, sizeof(cmd),
                 "/usr/bin/timeout -k 5 %.0f /bin/sh '%s' >> '%s/run.log' 2>&1",
                 remain, script, rundir);
    else
        snprintf(cmd, sizeof(cmd), "/bin/sh '%s' >> '%s/run.log' 2>&1",
                 script, rundir);

    p = popen(cmd, "r");
    if (!p) {
        fclose(log);
        if (err && errlen)
            snprintf(err, errlen, "no se pudo ejecutar run.sh");
        return -1;
    }
    while (fgets(line, sizeof(line), p))
        total += (long)strlen(line);
    {
        int status = pclose(p);
        int exit_rc = -1;

        if (status >= 0 && WIFEXITED(status))
            exit_rc = WEXITSTATUS(status);
        else if (status >= 0 && WIFSIGNALED(status))
            exit_rc = 128 + WTERMSIG(status);

        fprintf(log, "##### fin run.sh (rc=%d) #####\n", exit_rc);
        fclose(log);
        if (exit_rc != 0) {
            if (err && errlen) {
                if (cfg->timeout_sec > 0 && (exit_rc == 124 || exit_rc == 137))
                    snprintf(err, errlen, "timeout tras %d s (ver %s/run.log)",
                             cfg->timeout_sec, rundir);
                else
                    snprintf(err, errlen,
                             "run.sh termino con rc=%d (ver %s/run.log)",
                             exit_rc, rundir);
            }
            return -1;
        }
    }

    return 0;
}
