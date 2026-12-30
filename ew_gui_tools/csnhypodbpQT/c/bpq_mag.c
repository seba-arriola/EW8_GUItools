/*
 * bpq_mag.c - Magnitudes (fase 6): comunicacion directa por pipes con csnmags
 * (`--pipe`) usando las trazas, ventanas y puertas en memoria (cero archivos
 * temporales ni directorios de symlinks en /tmp).
 */
#include "bpq_capi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int bpq_mag_run_gates(const BpqConfig *cfg, const CsnhypodbpSolution *base,
                      const CsnhypodbpTrace *trace, int ntr,
                      const CsnhypodbpMagOvrRow *ovr, int novr,
                      unsigned kind_mask, const BpqMagGate *gates,
                      CsnhypodbpMagOut *out, char *err, size_t errn)
{
    const char *ewp, *ewh, *ewv;
    int gate_on[4] = { 0, 0, 0, 0 };
    double gate_min[4] = { 0.0, 0.0, 0.0, 0.0 };
    double gate_max[4] = { 0.0, 0.0, 0.0, 0.0 };
    int k, rc;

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

    if (gates) {
        for (k = 0; k < 4; k++) {
            gate_on[k] = gates[k].on ? 1 : 0;
            gate_min[k] = gates[k].min_deg;
            gate_max[k] = gates[k].max_deg;
        }
    }

    rc = csnhypodbp_mag_run_ex(ewp, ewh, ewv,
                               cfg->mag_config_file[0] ? cfg->mag_config_file
                                                       : NULL,
                               gates ? gate_on : NULL,
                               gates ? gate_min : NULL,
                               gates ? gate_max : NULL,
                               base, trace, ntr, ovr, novr, kind_mask,
                               out, err, errn);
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
