/*
 * bpq_mww.c - Panel `Mww` (fase 6.3): inversion de fase W on-demand.
 *
 * Fachada unica sobre `csnwphase` (libcsnwphase.a): la UI nunca ve su config ni
 * su struct de salida, solo `BpqMww*`/`BpqMwwResult*` y textos ya formateados.
 *
 * El camino es el del modulo de referencia: semilla (solucion + magnitud) ->
 * overrides de la tabla (`mww_over_*`) -> `csnwphase_input_prep` (ondas del
 * store/SDS + SAC_PZs + i_master/CMTSOLUTION) -> `csnwphase_run` (motor
 * vendorizado, deja `run.log`) -> `csnwphase_parse`. Cualquier fallo se reporta
 * con su texto real: primero el del parser, si no el primer error del log.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ewgui/db.h"
#include "ewgui/db_ids.h"

#include "csnwphase.h"
#include "csnhypodbp_mwwerr.h"
#include "csnhypodbp_mww_over.h"

#include "bpq_internal.h"

struct BpqMwwResult {
    CsnwphaseOut out;
};

struct BpqMww {
    CsnwphaseCfg    cfg;
    CsnwphaseInput  in;
    MwwOverrides    ov;
    char            rundir[BPQ_MAX_STR];
    char            workdir[BPQ_MAX_STR];
    char            runerr[512];
    char            summary[1024];
    char           *logtxt;       /* salida completa; NULL si no hay           */
    size_t          logcap;
    const char     *logsrc;       /* "full_output.txt" / "run.log" / ""        */
    BpqMwwResult    res;
    int             have_out;
    int             attempted;    /* 1 = ya se corrio (para Estado/Motivo)      */
    int             seeded;
    pthread_mutex_t proc_mu;
    pid_t           run_pgid;
    _Atomic int     cancel;
};

static void copy_str(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

BpqMww *bpq_mww_new(const BpqConfig *cfg, char *err, size_t errn)
{
    BpqMww *m;
    char path[BPQ_MAX_STR] = "";

    if (err && errn) err[0] = '\0';
    if (!cfg) {
        if (err && errn) snprintf(err, errn, "Mww: falta la configuracion");
        return NULL;
    }
    if (csnwphase_abi_check(sizeof(CsnwphaseCfg), sizeof(CsnwphaseInput)) != 0) {
        if (err && errn)
            snprintf(err, errn,
                     "Mww: ABI desfasada con libcsnwphase (recompila con make clean && make)");
        return NULL;
    }
    m = (BpqMww *)calloc(1, sizeof(*m));
    if (!m) {
        if (err && errn) snprintf(err, errn, "Mww: sin memoria");
        return NULL;
    }
    pthread_mutex_init(&m->proc_mu, NULL);
    csnwphase_resolve_path(path, sizeof(path), cfg->mww_config_file);
    if (csnwphase_cfg_load(&m->cfg, path) != 0) {
        if (err && errn)
            snprintf(err, errn, "Mww: no se pudo leer %s", path);
        pthread_mutex_destroy(&m->proc_mu);
        free(m);
        return NULL;
    }
    copy_str(m->workdir, sizeof(m->workdir), cfg->mww_workdir);
    copy_str(m->summary, sizeof(m->summary), "sin resultado: pulsa `Calculate`");
    return m;
}

void bpq_mww_reset_cancel(BpqMww *m)
{
    if (!m) return;
    pthread_mutex_lock(&m->proc_mu);
    atomic_store_explicit(&m->cancel, 0, memory_order_release);
    m->run_pgid = 0;
    pthread_mutex_unlock(&m->proc_mu);
}

void bpq_mww_cancel(BpqMww *m)
{
    if (!m) return;
    pthread_mutex_lock(&m->proc_mu);
    atomic_store_explicit(&m->cancel, 1, memory_order_release);
    if (m->run_pgid > 0) {
        kill(-m->run_pgid, SIGKILL);
        kill(m->run_pgid, SIGKILL);
    }
    pthread_mutex_unlock(&m->proc_mu);
}

void bpq_mww_free(BpqMww *m)
{
    if (!m) return;
    bpq_mww_cancel(m);
    pthread_mutex_destroy(&m->proc_mu);
    free(m->logtxt);
    free(m);
}

int bpq_mww_seeded(const BpqMww *m)
{
    return m ? m->seeded : 0;
}

const char *bpq_mww_rundir(const BpqMww *m)
{
    return m ? m->rundir : "";
}

/* Un run dir por solucion: la corrida no se mezcla con la anterior. */
static void build_rundir(BpqMww *m, const CsnhypodbpSolution *sol)
{
    time_t t = (time_t)sol->otime;
    struct tm tm;

    if (!gmtime_r(&t, &tm)) memset(&tm, 0, sizeof(tm));
    snprintf(m->rundir, sizeof(m->rundir), "%s/E%d_%u_%04d%02d%02d_%02d%02d%02d",
             m->workdir[0] ? m->workdir : "/tmp/csnhypodbp_mww", sol->qid,
             sol->version, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
}

int bpq_mww_seed(BpqMww *m, const CsnhypodbpSolution *sol, double mag,
                 char *err, size_t errn)
{
    struct tm tm;
    time_t t;

    if (err && errn) err[0] = '\0';
    if (!m || !sol) {
        if (err && errn) snprintf(err, errn, "Mww: falta la solucion semilla");
        return 0;
    }
    if (!(sol->otime > 0.0) || !isfinite(sol->lat) || !isfinite(sol->lon)) {
        if (err && errn)
            snprintf(err, errn, "Mww: la solucion no tiene origen/hipocentro");
        return 0;
    }
    if (!isfinite(mag) || mag <= 0.0) {
        /* Paridad GTK: si la solucion no trae magnitud, la semilla es
         * `MinMagnitude` del .d (default 6.0); no es una compuerta. */
        mag = (isfinite(m->cfg.min_magnitude) && m->cfg.min_magnitude > 0.0)
                  ? m->cfg.min_magnitude
                  : 6.0;
    }

    memset(&m->in, 0, sizeof(m->in));
    /* Redondear a centésimas antes de descomponer para que :59.996 acarree al
     * minuto siguiente en vez de imprimir :60.00 en la tabla y CMTSOLUTION. */
    {
        double ot_cs = floor(sol->otime * 100.0 + 0.5) / 100.0;
        double ot_fl = floor(ot_cs);

        t = (time_t)ot_fl;
        if (!gmtime_r(&t, &tm)) {
            if (err && errn) snprintf(err, errn, "Mww: origen fuera de rango");
            return 0;
        }
        m->in.year = tm.tm_year + 1900;
        m->in.month = tm.tm_mon + 1;
        m->in.day = tm.tm_mday;
        m->in.hour = tm.tm_hour;
        m->in.minute = tm.tm_min;
        m->in.second = (double)tm.tm_sec + (ot_cs - ot_fl);
    }
    m->in.latitude = sol->lat;
    m->in.longitude = sol->lon;
    m->in.depth_km = sol->depth;
    m->in.magnitude = mag;
    m->in.origin_epoch = sol->otime;
    snprintf(m->in.event_id, sizeof(m->in.event_id), "E%d", sol->qid);
    snprintf(m->in.origin_id, sizeof(m->in.origin_id), "%d:%d:%u", sol->qid,
             sol->mod, sol->version);
    copy_str(m->in.location, sizeof(m->in.location), "Chile");

    mww_over_init(&m->in, &m->cfg, &m->ov);
    build_rundir(m, sol);
    m->seeded = 1;
    m->have_out = 0;
    m->attempted = 0;
    m->logsrc = "";
    if (m->logtxt) m->logtxt[0] = '\0';
    memset(&m->res, 0, sizeof(m->res));
    copy_str(m->summary, sizeof(m->summary), "sin resultado: pulsa `Calculate`");
    m->runerr[0] = '\0';
    return 1;
}

int bpq_mww_rows(const BpqMww *m, BpqMwwParamRow *rows, int max)
{
    CsnwphaseParamRow raw[BPQ_MWW_MAX_ROWS];
    CsnwphaseCfg cfg;
    CsnwphaseInput in;
    int i, n = 0;

    if (!m || !rows || max <= 0 || !m->seeded) return 0;
    /* La tabla muestra lo que se va a ejecutar: overrides aplicados (si no, el
     * valor editado no se veria y la tabla mentiria). */
    cfg = m->cfg;
    in = m->in;
    mww_over_apply(&m->ov, &in, &cfg);
    if (csnwphase_params_build(&cfg, &in, raw, BPQ_MWW_MAX_ROWS, &n) != 0)
        return 0;
    if (n > max) n = max;
    for (i = 0; i < n; i++) {
        memset(&rows[i], 0, sizeof(rows[i]));
        copy_str(rows[i].name, sizeof(rows[i].name), raw[i].name);
        copy_str(rows[i].value, sizeof(rows[i].value), raw[i].value);
        copy_str(rows[i].source, sizeof(rows[i].source), raw[i].source);
        rows[i].field = raw[i].field;
        rows[i].derived = raw[i].derived;
    }
    return n;
}

int bpq_mww_edit(BpqMww *m, int field, const char *txt)
{
    double v = 0.0;

    if (!m || !m->seeded) return 0;
    if (field == CSNWPHASE_PF_ORIGIN_TIME) {
        if (mww_over_set_time(&m->ov, txt ? txt : "") != 0) {
            (void)mww_over_unset(&m->ov, field);
            return 0;
        }
        /* La tabla se rearma con el t0 nuevo (y su epoch). */
        return 1;
    }
    if (mww_field_limits(field, NULL, NULL) != 0) return 0;
    if (mww_field_parse(field, txt ? txt : "", &v) != 0) {
        (void)mww_over_unset(&m->ov, field);   /* ni un prefijo a medias */
        return 0;
    }
    return mww_over_set(&m->ov, field, v) == 0 ? 1 : 0;
}

int bpq_mww_field_limits(int field, double *lo, double *hi)
{
    return mww_field_limits(field, lo, hi);
}

/* Motivo real de un fallo: cancelación/timeout/input_prep directo; si falló
 * run.sh, la primera línea de error real del motor en run.log; luego runerr y
 * por último el mensaje genérico del parser. */
static void why(const BpqMww *m, char *out, size_t n)
{
    if (!out || !n) return;
    out[0] = '\0';
    if (m->runerr[0] &&
        (strncmp(m->runerr, "cancelado", 9) == 0 ||
         strncmp(m->runerr, "timeout ", 8) == 0)) {
        copy_str(out, n, m->runerr);
        return;
    }
    if (csnhypodbp_mww_first_error(m->rundir, out, n) == 0 && out[0])
        return;
    if (m->runerr[0])
        copy_str(out, n, m->runerr);
    else if (m->res.out.err[0])
        copy_str(out, n, m->res.out.err);
    else
        snprintf(out, n, "sin resultado (run dir %s)", m->rundir);
}

/* Lee un archivo COMPLETO a un buffer que crece (sin tope de 16 KB).
 * Devuelve los bytes (>=0) o -1; deja el buffer terminado en NUL. */
static int read_all(const char *path, char **buf, size_t *cap)
{
    FILE *f;
    size_t n = 0;

    if (!path || !buf || !cap)
        return -1;
    f = fopen(path, "rb");
    if (!f)
        return -1;
    if (!*buf || *cap < 4096) {
        size_t c = 65536;
        char *p = (char *)realloc(*buf, c);

        if (!p) {
            fclose(f);
            return -1;
        }
        *buf = p;
        *cap = c;
    }
    for (;;) {
        size_t got;

        if (n + 4096 + 1 > *cap) {
            size_t c = *cap * 2;
            char *p = (char *)realloc(*buf, c);

            if (!p) {
                if (*buf && *cap > 0)
                    (*buf)[n < *cap ? n : *cap - 1] = '\0';
                fclose(f);
                return -1;
            }
            *buf = p;
            *cap = c;
        }
        got = fread(*buf + n, 1, *cap - n - 1, f);
        n += got;
        if (got == 0)
            break;
    }
    (*buf)[n] = '\0';
    fclose(f);
    return (int)n;
}

/* Titular de una linea + salida completa del motor. */
static void build_texts(BpqMww *m)
{
    const CsnwphaseOut *o = &m->res.out;
    int got = -1;

    if (m->logtxt) m->logtxt[0] = '\0';
    m->logsrc = "";
    if (m->rundir[0]) {
        char path[BPQ_MAX_STR + 64];

        if (m->have_out && o->ok) {
            snprintf(path, sizeof(path), "%s/full_output.txt", m->rundir);
            if (csnwphase_log_write(m->rundir, path) > 0)
                got = read_all(path, &m->logtxt, &m->logcap);
        }
        if (got > 0) {
            m->logsrc = "full_output.txt";
        } else {
            /* Sin solución del motor (corrida que falló en un paso intermedio)
             * se muestra `run.log` COMPLETO para no ocultar stdout/stderr tras
             * secciones `(ausente)`. Si tampoco existe, cae a full_output.txt. */
            snprintf(path, sizeof(path), "%s/run.log", m->rundir);
            if (read_all(path, &m->logtxt, &m->logcap) > 0) {
                m->logsrc = "run.log";
            } else {
                snprintf(path, sizeof(path), "%s/full_output.txt", m->rundir);
                if (csnwphase_log_write(m->rundir, path) > 0 &&
                    read_all(path, &m->logtxt, &m->logcap) > 0)
                    m->logsrc = "full_output.txt";
            }
        }
    }

    if (!m->have_out || !o->ok) {
        char w[512];

        why(m, w, sizeof(w));
        snprintf(m->summary, sizeof(m->summary), "sin resultado: %s", w);
        return;
    }

    if (o->converged && isfinite(o->mw))
        snprintf(m->summary, sizeof(m->summary), "Mw %.2f   M0 %.3e N·m",
                 o->mw, o->m0);
    else
        snprintf(m->summary, sizeof(m->summary), "Mw —   M0 %.3e N·m", o->m0);
}

/* Ejecuta `run.sh` en su propio grupo de procesos para poder matarlo (junto con
 * wpinversion/wpinversion_gs/prep_kernels) al cancelar o cerrar la ventana.
 * Devuelve 0 = OK, -2 = cancelado, -3 = timeout, -1 = fallo del script. */
static int run_mww_script(BpqMww *m, const CsnwphaseCfg *cfg, double magnitude,
                          char *err, size_t errlen)
{
    char script[1024], logpath[1024], line[2048];
    FILE *log, *sf;
    int sync_fd[2];
    pid_t pid;
    int status = 0, reaped = 0, cancelled = 0, timedout = 0, rc = 0;
    time_t t0;

    if (err && errlen) err[0] = '\0';
    snprintf(script, sizeof(script), "%s/run.sh", m->rundir);
    if (csnwphase_run_script(cfg, m->rundir, script, magnitude) != 0) {
        if (err && errlen)
            snprintf(err, errlen, "no se pudo escribir %s", script);
        return -1;
    }

    snprintf(logpath, sizeof(logpath), "%s/run.log", m->rundir);
    log = fopen(logpath, "a");
    if (!log) {
        if (err && errlen)
            snprintf(err, errlen, "no se pudo abrir %s", logpath);
        return -1;
    }
    fprintf(log, "\n##### run.sh (ejecucion) #####\n");
    sf = fopen(script, "r");
    if (sf) {
        while (fgets(line, sizeof(line), sf))
            fputs(line, log);
        fclose(sf);
    }
    fprintf(log, "##### fin script run.sh #####\n");
    fclose(log);

    if (atomic_load_explicit(&m->cancel, memory_order_acquire)) {
        if (err && errlen) snprintf(err, errlen, "cancelado");
        return -2;
    }
    if (pipe(sync_fd) != 0) {
        if (err && errlen)
            snprintf(err, errlen, "pipe: %s", strerror(errno));
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        close(sync_fd[0]);
        close(sync_fd[1]);
        if (err && errlen)
            snprintf(err, errlen, "fork: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        int lfd;

        setpgid(0, 0);
        close(sync_fd[0]);   /* sync_fd[1] queda abierto hasta que muera el grupo */
        lfd = open(logpath, O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (lfd < 0) _exit(127);
        if (dup2(lfd, STDOUT_FILENO) < 0 || dup2(lfd, STDERR_FILENO) < 0)
            _exit(127);
        if (lfd > STDERR_FILENO) close(lfd);
        execl("/bin/sh", "sh", script, (char *)NULL);
        _exit(127);
    }

    setpgid(pid, pid);
    close(sync_fd[1]);
    pthread_mutex_lock(&m->proc_mu);
    m->run_pgid = pid;
    if (atomic_load_explicit(&m->cancel, memory_order_acquire)) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        cancelled = 1;
    }
    pthread_mutex_unlock(&m->proc_mu);

    t0 = time(NULL);
    while (!reaped) {
        struct pollfd pfd;

        pfd.fd = sync_fd[0];
        pfd.events = POLLIN | POLLHUP;
        pfd.revents = 0;
        (void)poll(&pfd, 1, 100);

        pthread_mutex_lock(&m->proc_mu);
        {
            const pid_t w = waitpid(pid, &status, WNOHANG);

            if (w == pid || (w < 0 && errno == ECHILD)) {
                m->run_pgid = 0;
                reaped = 1;
            }
            if (atomic_load_explicit(&m->cancel, memory_order_acquire))
                cancelled = 1;
        }
        pthread_mutex_unlock(&m->proc_mu);

        if (reaped) break;
        if (cancelled) break;
        if (cfg->timeout_sec > 0 && (time(NULL) - t0) >= cfg->timeout_sec) {
            timedout = 1;
            break;
        }
    }

    if (!reaped) {
        pthread_mutex_lock(&m->proc_mu);
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        m->run_pgid = 0;
        pthread_mutex_unlock(&m->proc_mu);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
    close(sync_fd[0]);
    if (atomic_load_explicit(&m->cancel, memory_order_acquire)) cancelled = 1;

    if (WIFEXITED(status)) rc = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) rc = 128 + WTERMSIG(status);
    else rc = -1;

    log = fopen(logpath, "a");
    if (log) {
        fprintf(log, "##### fin run.sh (rc=%d) #####\n", rc);
        fclose(log);
    }

    if (cancelled) {
        if (err && errlen) snprintf(err, errlen, "cancelado");
        return -2;
    }
    if (timedout) {
        if (err && errlen)
            snprintf(err, errlen, "timeout tras %d s (ver %s/run.log)",
                     cfg->timeout_sec, m->rundir);
        return -3;
    }
    if (rc != 0) {
        if (err && errlen)
            snprintf(err, errlen, "run.sh termino con rc=%d (ver %s/run.log)",
                     rc, m->rundir);
        return -1;
    }
    return 0;
}

BpqMwwResult *bpq_mww_run(BpqMww *m, int dry_run, char *err, size_t errn)
{
    CsnwphaseCfg cfg;
    CsnwphaseInput in;
    char ebuf[512] = "";
    int nsta = 0, ntr = 0, rc;

    if (err && errn) err[0] = '\0';
    if (!m || !m->seeded) {
        if (err && errn) snprintf(err, errn, "Mww: falta la semilla");
        return NULL;
    }

    if (atomic_load_explicit(&m->cancel, memory_order_acquire)) {
        copy_str(m->runerr, sizeof(m->runerr), "cancelado");
        build_texts(m);
        if (err && errn) copy_str(err, errn, m->runerr);
        return NULL;
    }

    cfg = m->cfg;
    in = m->in;
    mww_over_apply(&m->ov, &in, &cfg);
    m->attempted = 1;
    m->have_out = 0;
    memset(&m->res, 0, sizeof(m->res));
    m->runerr[0] = '\0';

    rc = csnwphase_input_prep(&cfg, &in, m->rundir, &nsta, &ntr, ebuf,
                              sizeof(ebuf));
    if (atomic_load_explicit(&m->cancel, memory_order_acquire)) {
        copy_str(m->runerr, sizeof(m->runerr), "cancelado");
        build_texts(m);
        if (err && errn) copy_str(err, errn, m->runerr);
        return NULL;
    }
    if (rc != 0) {
        copy_str(m->runerr, sizeof(m->runerr),
                 ebuf[0] ? ebuf : "no se pudo preparar la entrada (ondas/PZs)");
        build_texts(m);
        if (err && errn) copy_str(err, errn, m->runerr);
        return NULL;
    }

    if (dry_run)
        rc = csnwphase_run(&cfg, m->rundir, 1, in.magnitude, ebuf, sizeof(ebuf));
    else
        rc = run_mww_script(m, &cfg, in.magnitude, ebuf, sizeof(ebuf));

    if (rc == -2 || atomic_load_explicit(&m->cancel, memory_order_acquire)) {
        copy_str(m->runerr, sizeof(m->runerr), "cancelado");
        build_texts(m);
        if (err && errn) copy_str(err, errn, m->runerr);
        return NULL;
    }
    if (rc != 0 && ebuf[0]) copy_str(m->runerr, sizeof(m->runerr), ebuf);

    /* Aunque el wrapper salga != 0, si el motor dejo una solucion se muestra
     * (es lo que hace la GTK): el parseo es la fuente de verdad del resultado. */
    if (csnwphase_parse(m->rundir, &m->res.out) == 0 && m->res.out.ok)
        m->have_out = 1;

    build_texts(m);
    if (!m->have_out) {
        char w[512];

        why(m, w, sizeof(w));
        if (err && errn) copy_str(err, errn, w);
        return NULL;
    }
    return &m->res;
}

const BpqMwwResult *bpq_mww_result(const BpqMww *m)
{
    return (m && m->have_out) ? &m->res : NULL;
}

int bpq_mww_result_ok(const BpqMwwResult *r)
{
    return (r && r->out.ok) ? 1 : 0;
}

int bpq_mww_result_mag(const BpqMww *m, double *mw, int *nused)
{
    if (!m || !m->have_out || !m->res.out.ok || !isfinite(m->res.out.mw))
        return 0;
    if (mw) *mw = m->res.out.mw;
    if (nused) *nused = m->res.out.n_used;
    return 1;
}

const char *bpq_mww_summary(const BpqMww *m)
{
    return m ? m->summary : "";
}

const char *bpq_mww_log(const BpqMww *m)
{
    return (m && m->logtxt) ? m->logtxt : "";
}

const char *bpq_mww_log_source(const BpqMww *m)
{
    return (m && m->logsrc) ? m->logsrc : "";
}

int bpq_mww_result_rows(const BpqMww *m, BpqMwwResultRow *rows, int max)
{
    int i, n = 0;

    if (!m || !rows || max <= 0)
        return 0;

    if (m->have_out && m->res.out.ok) {
        CsnwphaseResultRow raw[24];

        if (csnwphase_result_rows(&m->res.out, raw, 24, &n) != 0)
            return 0;
        if (n > max) n = max;
        for (i = 0; i < n; i++) {
            memset(&rows[i], 0, sizeof(rows[i]));
            copy_str(rows[i].label, sizeof(rows[i].label), raw[i].label);
            copy_str(rows[i].value, sizeof(rows[i].value), raw[i].value);
        }
        return n;
    }

    /* Sin solucion: si hubo una corrida (o una carga), se dice el motivo real;
     * si no, la UI muestra "pulsa Calculate". */
    if (!m->attempted || max < 2)
        return 0;
    memset(rows, 0, 2 * sizeof(rows[0]));
    copy_str(rows[0].label, sizeof(rows[0].label), "Estado");
    copy_str(rows[0].value, sizeof(rows[0].value), "sin resultado");
    copy_str(rows[1].label, sizeof(rows[1].label), "Motivo");
    why(m, rows[1].value, sizeof(rows[1].value));
    return 2;
}

int bpq_mww_tensor_ready(const BpqMww *m)
{
    return (m && m->have_out && m->res.out.ok && m->res.out.converged &&
            isfinite(m->res.out.mw) && m->res.out.have_mt)
               ? 1
               : 0;
}

void bpq_mww_ball_snapshot(const BpqMww *m, BpqMwwBallCtx *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->dpr = 1.0;
    if (!m || !m->have_out) return;
    out->have_out = 1;
    if (!m->res.out.have_mt) return;
    out->have_mt = 1;
    out->m_rr = m->res.out.m_rr;
    out->m_tt = m->res.out.m_tt;
    out->m_pp = m->res.out.m_pp;
    out->m_rt = m->res.out.m_rt;
    out->m_rp = m->res.out.m_rp;
    out->m_tp = m->res.out.m_tp;
}

/* Resultado crudo para el dibujo de la playera (interno de c/). */
const void *bpq_mww_out_raw(const BpqMww *m)
{
    return (m && m->have_out) ? (const void *)&m->res.out : NULL;
}

/* Carga un rundir ya existente (parseo + textos) sin correr el motor. Es el
 * mismo camino que usa el panel al terminar, util para tests y diagnostico. */
int bpq_mww_load_rundir(BpqMww *m, const char *rundir)
{
    if (!m || !rundir || !rundir[0])
        return 0;
    copy_str(m->rundir, sizeof(m->rundir), rundir);
    m->attempted = 1;
    m->have_out = 0;
    m->runerr[0] = '\0';
    memset(&m->res, 0, sizeof(m->res));
    if (csnwphase_parse(m->rundir, &m->res.out) == 0 && m->res.out.ok)
        m->have_out = 1;
    build_texts(m);
    return m->have_out;
}

/* Rellena la fila de `tensor` con el mecanismo de la corrida. */
static void tensor_row(const BpqMww *m, const char *origin_id, EwGuiTensorRow *r)
{
    const CsnwphaseOut *o = &m->res.out;

    memset(r, 0, sizeof(*r));
    snprintf(r->tensor_id, sizeof(r->tensor_id), "%s:WPHASE", origin_id);
    snprintf(r->origin_id, sizeof(r->origin_id), "%s", origin_id);
    snprintf(r->method, sizeof(r->method), "%s", "WPHASE");
    snprintf(r->mechanism, sizeof(r->mechanism), "%s", "WCMT");
    r->m_rr = o->m_rr;
    r->m_tt = o->m_tt;
    r->m_pp = o->m_pp;
    r->m_rt = o->m_rt;
    r->m_rp = o->m_rp;
    r->m_tp = o->m_tp;
    r->scalar_moment = o->m0;
    r->have_planes = o->have_planes ? 1 : 0;
    if (o->have_planes) {
        r->strike1 = o->strike1;
        r->dip1 = o->dip1;
        r->rake1 = o->rake1;
        r->strike2 = o->strike2;
        r->dip2 = o->dip2;
        r->rake2 = o->rake2;
    }
}

/* epoch (UTC) que lleva pegado un id de evento `E<qid>-<yyyymmddhhmmss>`; <0 si
 * el id no trae la marca de tiempo. */
static double event_id_epoch(const char *eid)
{
    const char *p = eid ? strrchr(eid, '-') : NULL;
    struct tm tm;

    if (!p || strlen(p + 1) < 14) return -1.0;
    memset(&tm, 0, sizeof(tm));
    if (sscanf(p + 1, "%4d%2d%2d%2d%2d%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
               &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
        return -1.0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = 0;
    return (double)timegm(&tm);
}

/* Reusa el `event` del pipeline para el MISMO sismo: hypodb arma el id con la
 * hora de la PRIMERA solucion del grupo, que puede diferir en segundos de la
 * hora refinada; si no se reusa, el sismo se parte en dos eventos. Se exige el
 * mismo qid y |dt| <= 300 s (EventMaxDtSec). */
static int reuse_event(EwGuiDb *d, const char *qid, double otime, char *eid,
                       size_t n)
{
    EwGuiEventRow *rows = NULL;
    char prefix[32];
    int nr = 0, i, ok = 0;

    snprintf(prefix, sizeof(prefix), "E%s-", qid);
    if (ewguidb_query_recent_events(d, 168, &rows, &nr) < 0) return 0;
    for (i = 0; i < nr && !ok; i++) {
        double ot;

        if (strncmp(rows[i].event_id, prefix, strlen(prefix)) != 0) continue;
        ot = event_id_epoch(rows[i].event_id);
        if (ot > 0.0 && fabs(ot - otime) <= 300.0) {
            copy_str(eid, n, rows[i].event_id);
            ok = 1;
        }
    }
    if (rows) ewguidb_rows_free(rows);
    return ok;
}

int bpq_mww_save(BpqDb *db, const CsnhypodbpSolution *sol, int mod,
                 const char *algorithm, const BpqMww *m, char *msg, size_t n)
{
    EwGuiEventRow ev;
    EwGuiOriginRow ori;
    EwGuiMagRow mag;
    EwGuiTensorRow row;
    char eid[64] = "", oid[96] = "", mid[128] = "", tid[128] = "", qid[24] = "";
    void *ewdb;
    EwGuiDb *d;

    if (msg && n) msg[0] = '\0';
    if (!db || !sol) {
        if (msg && n) snprintf(msg, n, "sin solucion o sin base de datos");
        return 0;
    }
    if (!bpq_mww_tensor_ready(m)) {
        if (msg && n)
            snprintf(msg, n, "no hay mecanismo focal (pulsa Calculate)");
        return 0;
    }
    if (mod <= 0) {
        if (msg && n)
            snprintf(msg, n, "sin modulo de origen (mod) para el origin_id");
        return 0;
    }
    ewdb = bpq_db_ewguidb(db);
    if (!ewdb) {
        if (msg && n) snprintf(msg, n, "no hay conexion con la base hipocentral");
        return 0;
    }
    d = (EwGuiDb *)ewdb;

    /* Identidad del origin: si la solucion ya trae un `origin_id` valido (p. ej.
     * una solucion confirmada `<event>:<mod>:<version>` o una iteracion `:I`),
     * se reutiliza su `event_id` y su `origin_id`. */
    {
        char oev[64] = "";
        int omod = 0, oconf = 0;
        unsigned over = 0;

        if (sol->origin_id[0] &&
            ewgui_origin_id_parse(sol->origin_id, oev, sizeof(oev), &omod,
                                  &over, &oconf) == 0 &&
            oev[0] != '\0') {
            copy_str(eid, sizeof(eid), oev);
        }
    }
    snprintf(qid, sizeof(qid), "%d", sol->qid);
    if (!eid[0] &&
        (!reuse_event(d, qid, sol->otime, eid, sizeof(eid)) || eid[0] == '\0')) {
        if (ewgui_event_id(eid, sizeof(eid), qid, sol->otime) != 0) {
            if (msg && n) snprintf(msg, n, "id de evento demasiado largo");
            return 0;
        }
    }
    {
        int r1;
        char oev[64] = "";
        int omod = 0, oconf = 0;
        unsigned over = 0;
        int written;

        if (sol->origin_id[0] &&
            ewgui_origin_id_parse(sol->origin_id, oev, sizeof oev, &omod, &over,
                                  &oconf) == 0 &&
            omod == mod && strcmp(oev, eid) == 0) {
            written = snprintf(oid, sizeof oid, "%s", sol->origin_id);
            r1 = (written >= 0 && (size_t)written < sizeof oid) ? 0 : -1;
        } else {
            r1 = ewgui_origin_id(oid, sizeof(oid), eid, mod);
        }
        const int r2 = r1 == 0 ? ewgui_magnitude_id(mid, sizeof(mid), oid, "Mww")
                               : -9;
        const int r3 = r2 == 0 ? ewgui_tensor_id(tid, sizeof(tid), oid, "WPHASE")
                               : -9;

        if (r1 != 0 || r2 != 0 || r3 != 0) {
            if (msg && n)
                snprintf(msg, n, "ids (o=%d m=%d t=%d eid='%s' mod=%d)", r1, r2,
                         r3, eid, mod);
            return 0;
        }
    }

    /* 1. evento + origen (solo si faltan: si hypodb ya los creo, no se tocan). */
    memset(&ev, 0, sizeof(ev));
    copy_str(ev.event_id, sizeof(ev.event_id), eid);
    copy_str(ev.event_type, sizeof(ev.event_type), "EARTHQUAKE");
    if (ewguidb_upsert_event(d, &ev) != 0) {
        if (msg && n) snprintf(msg, n, "%s", ewguidb_last_error(d));
        return 0;
    }
    memset(&ori, 0, sizeof(ori));
    copy_str(ori.origin_id, sizeof(ori.origin_id), oid);
    copy_str(ori.event_id, sizeof(ori.event_id), eid);
    ewgui_epoch_to_iso(sol->otime, ori.origin_time, sizeof(ori.origin_time));
    ori.latitude = sol->lat;
    ori.longitude = sol->lon;
    ori.depth = sol->depth;
    copy_str(ori.author, sizeof(ori.author), "csnhypodbp");
    copy_str(ori.software, sizeof(ori.software), ewgui_software());
    copy_str(ori.location_algorithm, sizeof(ori.location_algorithm),
             algorithm ? algorithm : "");
    ori.azimuthal_gap = (sol->gap > 0) ? (double)sol->gap : NAN;
    ori.station_count = sol->nph;
    ori.standard_error = (sol->rms > 0.0) ? sol->rms : NAN;
    copy_str(ori.status, sizeof(ori.status), ewgui_origin_status(1));
    if (ewguidb_upsert_origin_if_absent(d, &ori) != 0) {
        if (msg && n) snprintf(msg, n, "%s", ewguidb_last_error(d));
        return 0;
    }

    /* 2. lo que aporta la fase W: magnitud Mww + mecanismo focal. */
    memset(&mag, 0, sizeof(mag));
    copy_str(mag.magnitude_id, sizeof(mag.magnitude_id), mid);
    copy_str(mag.origin_id, sizeof(mag.origin_id), oid);
    mag.magnitude_value = m->res.out.mw;
    copy_str(mag.magnitude_type, sizeof(mag.magnitude_type), "Mww");
    mag.mag_uncertainty = NAN;
    copy_str(mag.calculation_method, sizeof(mag.calculation_method), "WPHASE");
    mag.station_count = m->res.out.n_used;

    tensor_row(m, oid, &row);
    copy_str(row.tensor_id, sizeof(row.tensor_id), tid);

    if (ewguidb_upsert_magnitude(d, &mag) != 0 ||
        ewguidb_upsert_tensor(d, &row) != 0) {
        if (msg && n) snprintf(msg, n, "%s", ewguidb_last_error(d));
        return 0;
    }

    /* 3. la solucion con Mww pasa a preferida del evento (con su magnitud). */
    if (ewguidb_set_preferred(d, eid, oid, mid) != 0) {
        if (msg && n) snprintf(msg, n, "%s", ewguidb_last_error(d));
        return 0;
    }
    (void)ewguidb_notify_event(d, eid);

    if (msg && n)
        snprintf(msg, n, "Mww %.2f + tensor (WPHASE) en %s", m->res.out.mw, oid);
    return 1;
}
