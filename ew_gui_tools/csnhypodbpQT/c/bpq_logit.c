/*
 * bpq_logit.c - Log propio del modulo: `$EW_LOG/csnhypodbpQT_<YYYYMMDD>.log`.
 *
 * Consume la clave `LogFile` del .d siguiendo la convencion de csnrvQT /
 * csnstaevdispQT:
 *   - nombre literal del proceso ("csnhypodbpQT") para `diag.sh log csnhypodbpQT`;
 *   - si EW_LOG no existe o no es escribible, cae a flag=0 (consola) en vez
 *     de dejar que logit_init() aborte el proceso;
 *   - idempotente (evita doble fclose en un segundo logit_init).
 */
#include "bpq_capi.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <earthworm.h>
#include <earthworm_simple_funcs.h>

#define BPQ_LOG_NAME "csnhypodbpQT"

static int g_inited = 0;
static int g_flag   = 0;

int bpq_log_init(int log_file)
{
    int flag = log_file ? 1 : 0;
    const char *dir;

    if (g_inited) return g_flag;

    if (flag) {
        dir = getenv("EW_LOG");
        if (!dir || !*dir || access(dir, W_OK) != 0)
            flag = 0;
    }

    logit_init(BPQ_LOG_NAME, 0, 1024, flag);
    g_flag = flag;
    g_inited = 1;
    return flag;
}

void bpq_logf(const char *fmt, ...)
{
    char line[512];
    va_list ap;

    if (!g_inited || !fmt) return;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    logit("t", "%s", line);
}
