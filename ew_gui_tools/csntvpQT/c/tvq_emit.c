/* Formato de la picada publicada, byte-identico a csntvp_gui.c:320-326:
 *
 *   %d %d %d %d STA.CHAN.NET.LOC ?0 YYYYMMDDhhmmss.mmm 0 0 0 <fase> M
 *
 * El timestamp se arma campo a campo con gmtime (`%06.3f` sobre los segundos)
 * y se cambia la coma decimal por punto: `snprintf("%f")` depende de
 * LC_NUMERIC y el protocolo TYPE_PICK_SCNL no admite comas.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "tvq_capi.h"

int tvq_pick_msg_format(char *out, size_t n, int type, int mod, int inst,
                        int seq, const char *sta, const char *chan,
                        const char *net, const char *loc, char phase, double t)
{
    char ts[64];
    long long ms;
    time_t sec;
    int msec;
    struct tm tmv;
    int w;

    if (!out || n == 0 || !isfinite(t))
        return -1;

    ms = llround(t * 1000.0);
    sec = (time_t)(ms / 1000);
    msec = (int)(ms % 1000);
    if (msec < 0) {
        msec += 1000;
        sec -= 1;
    }

    if (!gmtime_r(&sec, &tmv))
        return -1;

    snprintf(ts, sizeof ts, "%04d%02d%02d%02d%02d%02d.%03d",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec, msec);

    w = snprintf(out, n, "%d %d %d %d %s.%s.%s.%s ?0 %s 0 0 0 %c M\n",
                 type, mod, inst, seq,
                 sta ? sta : "", chan ? chan : "", net ? net : "",
                 loc ? loc : "", ts,
                 (phase == 'S' || phase == 's') ? 'S' : 'P');
    return (w > 0 && (size_t)w < n) ? 0 : -1;
}
