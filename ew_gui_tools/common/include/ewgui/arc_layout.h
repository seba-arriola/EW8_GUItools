/******************************************************************************
 * arc_layout.h                                                               *
 *                                                                            *
 * Contrato de bytes compartido del mensaje TYPE_HYP2000ARC.                  *
 * Lo incluyen csnloc, hyp2000_ring, nlloc_ring y csnhypodbp para no duplicar  *
 * la definicion de la marca de solucion manual.                              *
 *                                                                            *
 * Marca de solucion manual (>=1 picada manual) en la LINEA 1 del ARC:        *
 *   offset 0-based 174 = campo eventID[4] (read_arc.h:214).                  *
 *   - La linea 1 de csnloc mide 197 bytes (hypo_out.c ARC_LINE1) y su memset  *
 *     deja 174 en blanco; ningun consumidor del proyecto lee 174 ni 197.     *
 *   - 'M' = solucion con al menos una picada manual; 'A' = solo automaticas. *
 *   - Ausente/en blanco debe interpretarse como automatica.                  *
 ******************************************************************************/
#ifndef EWGUI_ARC_LAYOUT_H
#define EWGUI_ARC_LAYOUT_H

#define EWGUI_ARC_MANUAL_OFF   174
#define EWGUI_ARC_MANUAL_CHAR  'M'
#define EWGUI_ARC_AUTO_CHAR    'A'
/* Campos que `csnhypodbp_parse_solution` lee por offset: hay que comprobar que
   caben en `len` ANTES de tocarlos (ver csnhypodbp_group.c). */
#define EWGUI_ARC_QID_OFF       136
#define EWGUI_ARC_QID_LEN        10
#define EWGUI_ARC_QID_LEGACY_OFF 161
#define EWGUI_ARC_QVER_OFF      178
#define EWGUI_ARC_QVER_LEN        4

/*
 * Modelo de velocidades / curvas de tiempos de llegada que uso el localizador
 * para esa solucion. Viaja en la LINEA 1, offsets 182..194 (13 chars). Mismo
 * estilo que la marca manual.
 *
 * PROHIBIDO ponerlo en 122..136: HYPOINVERSE lee la linea 1 como su resumen
 * (hyphs.for, FORMAT 1212 = `T123,2(A1,F3.2,F3.1)`) y en 122..136 espera las
 * magnitudes (BMTYPI/BMAGI/TEMPI). Un nombre como "iasp91" ahi hace abortar a
 * LOC con "Bad value during floating point read", y hyp2000_ring le pasa el ARC
 * de entrada VERBATIM (hyp2000_ring.c hypo_locate -> arcIn), asi que pierde el
 * evento. (El pad4[13] de read_arc.h no existe en el arbol: el lector real es
 * hyphs.for y usa ese tramo.)
 *
 * 182..194 queda fuera de la linea de HYPOINVERSE (179 chars; el FORMAT no lee
 * mas alla de 163) y de los campos del proyecto 136..145 (qid), 161, 174 (marca
 * manual) y 178..181 (version). La linea 1 mide 197 bytes (hypo_out.c
 * ARC_LINE1) y se normaliza a 197 en hyp2000_ring/nlloc_ring.
 *   csnloc       -> cfg->TauModel            (p.ej. "iasp91")
 *   hyp2000_ring -> clave VelocityModel      (p.ej. "CHILE_POTIN")
 *   nlloc_ring   -> banda ModelBand elegida  (p.ej. "N34-42_1.5k" / "CHILE_4k")
 * Lo lee hypodb_ingest -> origin.velocity_model.
 */
#define EWGUI_ARC_VMODEL_OFF   182
#define EWGUI_ARC_VMODEL_LEN   13

/*
 * Offsets LEGADOS del modelo (122..135) donde HYPOINVERSE espera magnitudes.
 * Solo sirven para que hyp2000_ring LIMPIE ese bloque de un ARC viejo antes de
 * darselo a LOC; no se escribe nunca ahi.
 */
#define EWGUI_ARC_VMODEL_LEGACY_OFF  122
#define EWGUI_ARC_VMODEL_LEGACY_END  136

/* BMTYPI: columna 123 (offset 122) = tipo de la magnitud preferida, un A1 del
 * formato de HYPOINVERSE (L=ML, B=Mb, S=Ms, W=Mwp). Es lo unico que se escribe
 * en ese tramo: BMAGI/TEMPI (124..129) siguen en blanco. */
#define EWGUI_ARC_BMTYPI_OFF         122

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Normaliza YYYYMMDDHHMM + centesimas enteras I5 en una tarjeta de fase ARC
 * (>= 50 bytes) con acarreo real de calendario cuando cs >= 6000, cs >= 10000
 * o cs < 0, dejando siempre YYYYMMDDHHMMSS.ss con 00.00 <= SS.ss < 60.00.
 * En tarjetas S con KSRK ('S' en 46 o 47), HYPOINVERSE actualiza KS(K)
 * (cols 42-46, offset 41..45) al desplazar el minuto de origen (NSHIF). */
static inline void ewgui_arc_normalize_phase_time(char *line)
{
    char sec[6], b[8], out[64];
    struct tm t, out_tm;
    time_t base_min, full_sec;
    long long total_cs, rem_cs;
    int use_s_col = (line[14] == 'S' && (line[46] == 'S' || line[47] == 'S'));

    memcpy(sec, line + (use_s_col ? 41 : 29), 5);
    sec[5] = '\0';
    if (strchr(sec, '.')) return;

    memset(&t, 0, sizeof(t));
    memcpy(b, line + 17, 4); b[4] = '\0'; t.tm_year = atoi(b) - 1900;
    memcpy(b, line + 21, 2); b[2] = '\0'; t.tm_mon  = atoi(b) - 1;
    memcpy(b, line + 23, 2); b[2] = '\0'; t.tm_mday = atoi(b);
    memcpy(b, line + 25, 2); b[2] = '\0'; t.tm_hour = atoi(b);
    memcpy(b, line + 27, 2); b[2] = '\0'; t.tm_min  = atoi(b);
    if (t.tm_year < 0) return;

    base_min = timegm(&t);
    total_cs = (long long)base_min * 100LL + strtoll(sec, NULL, 10);
    full_sec = (time_t)(total_cs / 100LL);
    rem_cs   = total_cs % 100LL;
    if (rem_cs < 0) { full_sec -= 1; rem_cs += 100LL; }

    if (!gmtime_r(&full_sec, &out_tm)) return;
    snprintf(out, sizeof(out), "%04d%02d%02d%02d%02d%02d.%02lld",
             out_tm.tm_year + 1900, out_tm.tm_mon + 1, out_tm.tm_mday,
             out_tm.tm_hour, out_tm.tm_min, out_tm.tm_sec, rem_cs);
    memcpy(line + 17, out, 17);
    if (line[14] == 'S')
        memcpy(line + 41, out + 12, 5);
}

#endif /* EWGUI_ARC_LAYOUT_H */
