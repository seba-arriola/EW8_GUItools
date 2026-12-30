/*
 * test_manual_state.c - Overlay manual EN MEMORIA POR EVENTO (sin archivos).
 *
 * Verifica:
 *   - la clave del evento es `qid:otime`; el formato viejo `<qid>:<mod>:<ver>`
 *     se acepta si coincide el qid; dos eventos con mismo qid de sesiones
 *     distintas (`qid:otime1` vs `qid:otime2`) NO se mezclan;
 *   - conmutar entre eventos (`bpq_manual_select_event`) aisla y conserva en
 *     RAM los borradores de cada evento sin tocar disco;
 *   - clave vacia o NULL devuelve -2 y no toca la lista activa;
 *   - `bpq_manual_drop_event` limpia el borrador del evento confirmado sin
 *     afectar a otros eventos en la sesion.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bpq_capi.h"

static int g_checks = 0;
static int g_fail = 0;

#define CK(cond) do {                                                          \
    g_checks++;                                                                \
    if (!(cond)) {                                                             \
        g_fail++;                                                              \
        fprintf(stderr, "FALLA %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
    }                                                                          \
} while (0)

static int count_phase(char ph)
{
    CsnhypodbpManualPick all[CSNHYPODBP_MANUAL_MAX];
    int n = bpq_manual_list(all, CSNHYPODBP_MANUAL_MAX);
    int i, k = 0;

    for (i = 0; i < n; i++)
        if (all[i].phase == ph) k++;
    return k;
}

int main(void)
{
    const char *ev  = "2022100320:1792877847.000000";
    const char *ev2 = "2022100321:1792877900.000000";
    const char *ev_same_qid_other_day = "2022100320:1792977847.000000";

    bpq_manual_reset_all();

    /* --- 1. emparejamiento de claves -------------------------------------- */
    CK(bpq_manual_key_matches("2022100320:162:2", ev) == 1);
    CK(bpq_manual_key_matches(ev, ev) == 1);
    CK(bpq_manual_key_matches("2022100321:162:2", ev) == 0);
    CK(bpq_manual_key_matches(ev, ev_same_qid_other_day) == 0);
    CK(bpq_manual_key_matches("", ev) == 1);
    CK(bpq_manual_key_matches("no-es-un-qid", ev) == 0);

    /* --- 2. aislamiento por evento en RAM --------------------------------- */
    CK(bpq_manual_select_event(ev) == 0);
    CK(bpq_manual_count() == 0);
    CK(bpq_manual_set("PB01", "HHZ", 'P', 100.25) == 0);
    CK(bpq_manual_set("PB01", "HHN", 'S', 112.50) == 0);
    CK(bpq_manual_count() == 2);
    CK(count_phase('P') == 1 && count_phase('S') == 1);

    /* Cambiar a ev2: nace vacio sin perder el borrador de ev */
    CK(bpq_manual_select_event(ev2) == 0);
    CK(bpq_manual_count() == 0);
    CK(bpq_manual_set("GO04", "", 'P', 200.75) == 0);
    CK(bpq_manual_count() == 1);

    /* Volver a ev restaura sus 2 picadas */
    CK(bpq_manual_select_event(ev) == 1);
    CK(bpq_manual_count() == 2);
    CK(count_phase('P') == 1 && count_phase('S') == 1);

    /* Mismo qid de otra sesion (otro otime): no contamina */
    CK(bpq_manual_select_event(ev_same_qid_other_day) == 0);
    CK(bpq_manual_count() == 0);

    /* --- 3. clave vacia/NULL: -2 y no altera la lista activa -------------- */
    CK(bpq_manual_select_event(ev2) == 1);
    CK(bpq_manual_count() == 1);
    CK(bpq_manual_select_event("") == -2);
    CK(bpq_manual_select_event(NULL) == -2);
    CK(bpq_manual_count() == 1);
    {
        CsnhypodbpManualPick got[4];
        int ng = bpq_manual_list(got, 4);
        CK(ng == 1);
        CK(strcmp(got[0].sta, "GO04") == 0);
        CK(got[0].chan[0] == '\0');
        CK(got[0].phase == 'P');
    }

    /* --- 4. drop_event (Confirm): limpia ev y deja ev2 intacto ------------ */
    bpq_manual_drop_event(ev);
    CK(bpq_manual_count() == 1); /* ev2 sigue activo e intacto */
    CK(bpq_manual_select_event(ev) == 0);
    CK(bpq_manual_count() == 0);
    CK(bpq_manual_select_event(ev2) == 1);
    CK(bpq_manual_count() == 1);

    bpq_manual_reset_all();
    CK(bpq_manual_count() == 0);

    printf("== manual_state checks=%d fallas=%d ==\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
