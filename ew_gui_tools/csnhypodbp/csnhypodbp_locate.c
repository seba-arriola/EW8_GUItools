#include "csnhypodbp_locate.h"
#include "csnhypodbp_magmarks.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <trace_buf.h>
#include <ewgui/arc_layout.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* Borra recursivamente un directorio de trabajo temporal del motor Fortran/NLLoc. */
static void rm_tree(const char *path)
{
    DIR *d;
    struct dirent *de;
    struct stat st;

    if (!path || !path[0]) return;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        (void)unlink(path);
        return;
    }
    d = opendir(path);
    if (d) {
        while ((de = readdir(d)) != NULL) {
            char sub[1024];
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                continue;
            snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name);
            rm_tree(sub);
        }
        closedir(d);
    }
    (void)rmdir(path);
}

/* Crea el directorio (y sus padres) si no existe. 0 = existe o se creo. */
static int mkdir_p(const char *path)
{
    char        tmp[1024];
    char       *p;
    size_t      len;
    struct stat st;

    if (!path || !path[0]) return -1;
    if (stat(path, &st) == 0) return S_ISDIR(st.st_mode) ? 0 : -1;

    snprintf(tmp, sizeof(tmp), "%s", path);
    len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';

    for (p = tmp + 1; *p != '\0'; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* Ejecuta `argv[0]` directamente (sin shell ni archivos en /tmp) alimentando
 * `in_buf[0..in_len)` por stdin y capturando stdout + stderr por pipes, con
 * timeout y cancelacion. Devuelve:
 *   0 = OK, -1 = error local, -2 = cancelado, -3 = timeout, o exit code del hijo. */
static int run_pipe(const char *cwd, char *const argv[],
                    const void *in_buf, size_t in_len,
                    char *out, size_t outn,
                    char *err_out, size_t err_outn,
                    int timeout_sec, volatile int *cancel,
                    char *err, size_t errlen)
{
    int pin[2] = { -1, -1 }, pout[2] = { -1, -1 }, perr[2] = { -1, -1 };
    pid_t pid;
    int status = 0, timedout = 0, cancelled = 0;
    size_t in_pos = 0, nout = 0, nerr = 0;
    int in_open = 1, out_open = 1, err_open = 1;
    time_t t0;
    static volatile int sigpipe_ignored = 0;

    if (err && errlen) err[0] = '\0';
    if (out && outn) out[0] = '\0';
    if (err_out && err_outn) err_out[0] = '\0';
    if (!argv || !argv[0]) {
        if (err) snprintf(err, errlen, "argv invalido");
        return -1;
    }
    if (!sigpipe_ignored) {
        signal(SIGPIPE, SIG_IGN);
        sigpipe_ignored = 1;
    }

    if (pipe(pin) != 0 || pipe(pout) != 0 || pipe(perr) != 0) {
        if (err) snprintf(err, errlen, "pipe: %s", strerror(errno));
        if (pin[0] >= 0) { close(pin[0]); close(pin[1]); }
        if (pout[0] >= 0) { close(pout[0]); close(pout[1]); }
        if (perr[0] >= 0) { close(perr[0]); close(perr[1]); }
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        if (err) snprintf(err, errlen, "fork: %s", strerror(errno));
        close(pin[0]); close(pin[1]);
        close(pout[0]); close(pout[1]);
        close(perr[0]); close(perr[1]);
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0);
        close(pin[1]);
        close(pout[0]);
        close(perr[0]);
        if (dup2(pin[0], STDIN_FILENO) < 0 ||
            dup2(pout[1], STDOUT_FILENO) < 0 ||
            dup2(perr[1], STDERR_FILENO) < 0)
            _exit(127);
        close(pin[0]);
        close(pout[1]);
        close(perr[1]);
        if (cwd && cwd[0] && chdir(cwd) != 0)
            _exit(126);
        execv(argv[0], argv);
        _exit(127);
    }

    close(pin[0]);
    close(pout[1]);
    close(perr[1]);
    if (!in_buf || in_len == 0) {
        close(pin[1]);
        pin[1] = -1;
        in_open = 0;
    } else {
        fcntl(pin[1], F_SETFL, fcntl(pin[1], F_GETFL, 0) | O_NONBLOCK);
    }
    fcntl(pout[0], F_SETFL, fcntl(pout[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(perr[0], F_SETFL, fcntl(perr[0], F_GETFL, 0) | O_NONBLOCK);

    t0 = time(NULL);
    while (in_open || out_open || err_open) {
        struct pollfd pfds[3];
        int nf = 0, idx_in = -1, idx_out = -1, idx_err = -1;

        if (in_open) {
            idx_in = nf;
            pfds[nf].fd = pin[1];
            pfds[nf].events = POLLOUT;
            pfds[nf].revents = 0;
            nf++;
        }
        if (out_open) {
            idx_out = nf;
            pfds[nf].fd = pout[0];
            pfds[nf].events = POLLIN | POLLHUP;
            pfds[nf].revents = 0;
            nf++;
        }
        if (err_open) {
            idx_err = nf;
            pfds[nf].fd = perr[0];
            pfds[nf].events = POLLIN | POLLHUP;
            pfds[nf].revents = 0;
            nf++;
        }

        if (nf > 0)
            (void)poll(pfds, (nfds_t)nf, 100);

        if (idx_in >= 0 && (pfds[idx_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t w = write(pin[1], (const uint8_t *)in_buf + in_pos,
                              in_len - in_pos);
            if (w > 0) {
                in_pos += (size_t)w;
                if (in_pos >= in_len) {
                    close(pin[1]);
                    pin[1] = -1;
                    in_open = 0;
                }
            } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                       errno != EINTR) {
                close(pin[1]);
                pin[1] = -1;
                in_open = 0;
            }
        }
        if (idx_out >= 0 && (pfds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            char chunk[8192];
            for (;;) {
                ssize_t r = read(pout[0], chunk, sizeof(chunk));
                if (r > 0) {
                    if (out && outn && nout < outn - 1) {
                        size_t cp = (size_t)r;
                        if (cp > outn - 1 - nout) cp = outn - 1 - nout;
                        memcpy(out + nout, chunk, cp);
                        nout += cp;
                        out[nout] = '\0';
                    }
                } else if (r == 0) {
                    close(pout[0]);
                    pout[0] = -1;
                    out_open = 0;
                    break;
                } else {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        close(pout[0]);
                        pout[0] = -1;
                        out_open = 0;
                    }
                    break;
                }
            }
        }
        if (idx_err >= 0 && (pfds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            char chunk[4096];
            for (;;) {
                ssize_t r = read(perr[0], chunk, sizeof(chunk));
                if (r > 0) {
                    if (err_out && err_outn && nerr < err_outn - 1) {
                        size_t cp = (size_t)r;
                        if (cp > err_outn - 1 - nerr) cp = err_outn - 1 - nerr;
                        memcpy(err_out + nerr, chunk, cp);
                        nerr += cp;
                        err_out[nerr] = '\0';
                    }
                } else if (r == 0) {
                    close(perr[0]);
                    perr[0] = -1;
                    err_open = 0;
                    break;
                } else {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        close(perr[0]);
                        perr[0] = -1;
                        err_open = 0;
                    }
                    break;
                }
            }
        }

        if (cancel && *cancel) { cancelled = 1; break; }
        if (timeout_sec > 0 && (time(NULL) - t0) >= timeout_sec) {
            timedout = 1;
            break;
        }
    }

    if (pin[1] >= 0) close(pin[1]);
    if (pout[0] >= 0) close(pout[0]);
    if (perr[0] >= 0) close(perr[0]);

    if (cancelled || timedout) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
    }
    waitpid(pid, &status, 0);
    if (out && outn) out[nout] = '\0';
    if (err_out && err_outn) err_out[nerr] = '\0';

    if (cancelled) {
        if (err) snprintf(err, errlen, "cancelado");
        return -2;
    }
    if (timedout) {
        if (err) snprintf(err, errlen, "timeout tras %d s", timeout_sec);
        return -3;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) {
        if (err) snprintf(err, errlen, "senal %d", WTERMSIG(status));
        return 128 + WTERMSIG(status);
    }
    return -1;
}

static const CsnhypodbpLocator *find_locator(const CsnhypodbpLocator *list, int n, const char *name)
{
    int i;
    if (!list || !name) return NULL;
    for (i = 0; i < n; i++)
        if (strcmp(list[i].name, name) == 0) return &list[i];
    return NULL;
}

/* Escribe una copia de un .d reemplazando/anadiendo overrides por clave.
 * El primer token de la linea manda: `DumpHypoX` no casa con `DumpHypo`. */
int csnhypodbp_cfg_copy(const char *src, const char *dst,
                        const CsnhypodbpCfgOverride *ovr, int novr)
{
    FILE *in, *out;
    char line[1024];
    int *done;
    int i, rc = 0;

    if (!src || !dst || novr < 0 || (novr > 0 && !ovr)) return -1;
    in = fopen(src, "r");
    if (!in) return -1;
    out = fopen(dst, "w");
    if (!out) { fclose(in); return -1; }
    done = calloc((size_t)(novr > 0 ? novr : 1), sizeof(*done));
    if (!done) { fclose(in); fclose(out); return -1; }

    while (fgets(line, sizeof(line), in)) {
        const char *p = line;
        int matched = -1;

        while (*p == ' ' || *p == '\t') p++;
        for (i = 0; i < novr; i++) {
            size_t klen = strlen(ovr[i].key);

            if (strncmp(p, ovr[i].key, klen) == 0 &&
                (p[klen] == '\0' || p[klen] == ' ' || p[klen] == '\t' ||
                 p[klen] == '\n' || p[klen] == '\r')) {
                matched = i;
                break;
            }
        }
        if (matched >= 0) {
            if (!done[matched]) {
                fprintf(out, "%s %s\n", ovr[matched].key, ovr[matched].value);
                done[matched] = 1;
            }
        } else {
            fputs(line, out);
        }
    }
    for (i = 0; i < novr; i++)
        if (!done[i]) fprintf(out, "%s %s\n", ovr[i].key, ovr[i].value);
    if (ferror(in) || ferror(out)) rc = -1;
    free(done);
    fclose(in);
    if (fclose(out) != 0) rc = -1;
    return rc;
}

int csnhypodbp_cfg_with_fixdepth(const char *src, const char *dst, double fix_depth_km)
{
    return csnhypodbp_cfg_with_refiner_opts(src, dst, NULL, fix_depth_km);
}

int csnhypodbp_cfg_with_refiner_opts(const char *src, const char *dst,
                                     const char *workdir, double fix_depth_km)
{
    CsnhypodbpCfgOverride ovr[2];
    char value[32];
    int n = 0;

    if (workdir && workdir[0]) {
        ovr[n].key = "WorkDir";
        ovr[n].value = workdir;
        n++;
    }
    if (fix_depth_km >= 0.0) {
        snprintf(value, sizeof(value), "%.3f", fix_depth_km);
        ovr[n].key = "FixedDepthKm";
        ovr[n].value = value;
        n++;
    }
    return csnhypodbp_cfg_copy(src, dst, n > 0 ? ovr : NULL, n);
}

/* 1 = conservar el directorio temporal del motor Fortran/3rd-party (hyp2000 /
   NLLoc) para poder diagnosticar un `locate` que falla. */
static int g_keep_tmp = 0;

void csnhypodbp_locate_keep_tmp(int on) { g_keep_tmp = on ? 1 : 0; }

static void fmt_pick_time(char *out, size_t n, double t)
{
    time_t sec = (time_t)t;
    double frac = t - (double)sec;
    struct tm *tm;
    int ms;

    if (frac < 0.0) frac = 0.0;
    ms = (int)(frac * 1000.0 + 0.5);
    if (ms >= 1000) { ms -= 1000; sec += 1; }   /* redondeo de milisegundos */
    tm = gmtime(&sec);
    if (!tm) { snprintf(out, n, "19700101000000.000"); return; }
    /* %02d.%03d y NO %06.3f: ese ancho mete un ESPACIO cuando los segundos son
       < 10 (p.ej. " 7.000"), el token del tiempo se parte en dos y csnloc
       descarta la picada (su sscanf de YYYYMMDDHHMMSS.sss falla). */
    {
        char b[32];
        snprintf(b, sizeof(b), "%04d%02d%02d%02d%02d%02d.%03d",
                 tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                 tm->tm_hour, tm->tm_min, tm->tm_sec, ms);
        snprintf(out, n, "%s", b);
    }
}

/* ------------------------------------------------------------------ */
/* Writers puros                                                       */
/* ------------------------------------------------------------------ */
int csnhypodbp_picks_write(const char *path, int type, int mod, int inst,
                           const CsnhypodbpSolution *base,
                           const CsnhypodbpManualPick *mp, int nmp)
{
    FILE *fp = fopen(path, "w");
    unsigned char seq = 0;
    char ts[32];
    int i;
    if (!fp) return -1;
    if (base) {
        for (i = 0; i < base->npicks; i++) {
            const CsnhypodbpPick *pk = &base->picks[i];
            fmt_pick_time(ts, sizeof(ts), pk->t_pick);
            /* net/loc REALES del ARC, no "--": HYPOINVERSE empareja por
               STA+NET+COMP3+LOC contra estaciones_hyp.sta (LET 5 2 3 0 0) y con
               "--" rechaza TODAS las fases; LOC abandona el evento y el
               refinador devuelve "sin localizacion". */
            fprintf(fp, "%d %d %d %d %s.%s.%s.%s ?0 %s 0 0 0 %c %c\n",
                    type, mod, inst, seq++, pk->sta, pk->chan,
                    pk->net[0] ? pk->net : "--", pk->loc[0] ? pk->loc : "--",
                    ts, pk->phase, pk->manual ? 'M' : 'A');
        }
    }
    for (i = 0; i < nmp; i++) {
        /* El overlay manual no guarda net/loc: se heredan de la solucion base
           por estacion (si la tiene); si no, "--". */
        const char *mnet = "--", *mloc = "--";
        int k;
        for (k = 0; base && k < base->npicks; k++) {
            if (strcmp(base->picks[k].sta, mp[i].sta) == 0) {
                if (base->picks[k].net[0]) mnet = base->picks[k].net;
                if (base->picks[k].loc[0]) mloc = base->picks[k].loc;
                break;
            }
        }
        fmt_pick_time(ts, sizeof(ts), mp[i].t);
        fprintf(fp, "%d %d %d %d %s.%s.%s.%s ?0 %s 0 0 0 %c M\n",
                type, mod, inst, seq++, mp[i].sta, mp[i].chan, mnet, mloc,
                ts, mp[i].phase);
    }
    fclose(fp);
    return (base ? base->npicks : 0) + nmp;
}

int csnhypodbp_hypos_write(const char *path, const CsnhypodbpSolution *sol,
                           const CsnhypodbpTrace *trace, int ntr)
{
    FILE *fp = fopen(path, "w");
    int i, k;
    if (!fp || !sol) { if (fp) fclose(fp); return -1; }
    fprintf(fp, "{\"event\":\"%010d\",\"id\":%d,\"version\":%u,\"t0\":%.3f,"
                "\"lat\":%.4f,\"lon\":%.4f,\"depth_km\":%.1f,\"nphases\":%d,"
                "\"rms_sec\":%.3f,\"phases\":[",
            sol->qid, sol->qid, sol->version, sol->otime,
            sol->lat, sol->lon, sol->depth, sol->nph, sol->rms);
    for (i = 0; i < sol->npicks; i++) {
        const CsnhypodbpPick *pk = &sol->picks[i];
        char net[16] = "", loc[16] = "", chan[16] = "";

        /* El SCNL de la picada manda: el trace solo completa lo que falte. Antes
         * se arrancaba con "--" y, si el trace no tenia la traza (p. ej. una P
         * manual fuera de las 48), csnmags descartaba la estacion en silencio. */
        snprintf(net, sizeof(net), "%s", pk->net);
        snprintf(loc, sizeof(loc), "%s", pk->loc);
        snprintf(chan, sizeof(chan), "%s", pk->chan);
        for (k = 0; k < ntr; k++) {
            if (strcmp(trace[k].sta, pk->sta) != 0) continue;
            if (chan[0] && strcmp(trace[k].chan, chan) != 0) continue;
            if (!chan[0]) snprintf(chan, sizeof(chan), "%s", trace[k].chan);
            if (!net[0] || strcmp(net, "--") == 0)
                snprintf(net, sizeof(net), "%s", trace[k].net);
            if (!loc[0] || strcmp(loc, "--") == 0)
                snprintf(loc, sizeof(loc), "%s", trace[k].loc);
            break;
        }
        if (!net[0]) snprintf(net, sizeof(net), "%s", "--");
        if (!loc[0]) snprintf(loc, sizeof(loc), "%s", "--");
        fprintf(fp, "%s{\"sta\":\"%s\",\"net\":\"%s\",\"chan\":\"%s\",\"loc\":\"%s\","
                    "\"phase\":\"%c\",\"t_epoch\":%.3f}",
                i ? "," : "", pk->sta, net, chan, loc,
                pk->phase, pk->t_pick);
    }
    fprintf(fp, "]}\n");
    fclose(fp);
    return 0;
}

int csnhypodbp_hypos_write_mag(const char *path,
                               const CsnhypodbpSolution *refined,
                               const CsnhypodbpSolution *picked,
                               const CsnhypodbpTrace *trace, int ntr)
{
    CsnhypodbpSolution magsol;
    int i, n = 0;

    if (!refined || !picked) return -1;
    magsol = *refined;
    magsol.npicks = 0;
    for (i = 0; i < picked->npicks && n < CSNHYPODBP_MAX_PICKS; i++) {
        if (picked->picks[i].phase != 'P') continue;
        magsol.picks[n++] = picked->picks[i];
    }
    magsol.npicks = n;
    magsol.nph = n;
    return csnhypodbp_hypos_write(path, &magsol, trace, ntr);
}

int csnhypodbp_trace_write(const char *path, const CsnhypodbpTrace *tr, int n)
{
    FILE *fp = fopen(path, "wb");
    int i;
    if (!fp) return -1;
    for (i = 0; i < n; i++) {
        TRACE2_HEADER h;
        int32_t *buf;
        long k;
        if (tr[i].nsamp <= 0 || !tr[i].samples || tr[i].rate <= 0.0) continue;
        memset(&h, 0, sizeof(h));
        h.nsamp     = (int)tr[i].nsamp;
        h.starttime = tr[i].oldest;
        h.endtime   = tr[i].oldest + (double)(tr[i].nsamp - 1) / tr[i].rate;
        h.samprate  = tr[i].rate;
        snprintf(h.sta, sizeof(h.sta), "%s", tr[i].sta);
        snprintf(h.net, sizeof(h.net), "%s", tr[i].net);
        snprintf(h.chan, sizeof(h.chan), "%s", tr[i].chan);
        snprintf(h.loc, sizeof(h.loc), "%s", tr[i].loc);
        h.version[0] = '2'; h.version[1] = '0';
        h.datatype[0] = 'i'; h.datatype[1] = '4'; h.datatype[2] = '\0';
        fwrite(&h, sizeof(h), 1, fp);
        buf = malloc((size_t)tr[i].nsamp * sizeof(int32_t));
        if (!buf) { fclose(fp); return -1; }
        for (k = 0; k < tr[i].nsamp; k++)
            buf[k] = (tr[i].samples[k] == INT32_MAX) ? 0 : tr[i].samples[k];
        fwrite(buf, sizeof(int32_t), (size_t)tr[i].nsamp, fp);
        free(buf);
    }
    fclose(fp);
    return 0;
}

/* Salta el preambulo que algunos refinadores escriben en stdout antes del ARC
   (HYPOINVERSE imprime "NNN STATIONS READ IN." al leer el .sta). Devuelve el
   puntero a la linea que parece cabecera de ARC (>=160 chars y los 12 primeros
   digitos = YYYYMMDDHHMM), o NULL si no hay ninguna.

   Ojo con los segundos: NLLoc los escribe en un campo de ancho fijo con
   relleno de espacios, asi que con segundo < 10 la linea 1 empieza
   "202610291700 6..." y NO tiene 14 digitos seguidos. Exigir 14 digitos (como
   antes) rechazaba un ARC de NLLoc perfectamente valido; el umbral de 160
   sigue dejando fuera el preambulo de texto. */
char *csnhypodbp_arc_skip_preamble(char *buf)
{
    char *p = buf;
    while (p && *p) {
        char *eol = strchr(p, '\n');
        size_t l = eol ? (size_t)(eol - p) : strlen(p);
        if (l >= 160) {
            int i, ok = 1;
            for (i = 0; i < 12; i++) {
                if (p[i] < '0' || p[i] > '9') { ok = 0; break; }
            }
            /* Tras YYYYMMDDHHMM tiene que venir el segundo: "SS" o el campo
               con relleno (" S" / "   S"). */
            if (ok) {
                ok = 0;
                for (i = 12; i < 16; i++) {
                    if (p[i] >= '0' && p[i] <= '9') { ok = 1; break; }
                }
            }
            if (ok) return p;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return NULL;
}

int csnhypodbp_arc_extract(const char *logtext, char *out, size_t outn)
{
    const char *p = logtext;
    int in = 0, have = 0;
    size_t n = 0;
    if (outn) out[0] = '\0';
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        if (strstr(line, "--- HYP2000ARC evento")) {
            /* Bloque NUEVO: se descarta el anterior. La ventana deslizante emite
               una solucion por pasada y el representante es la ULTIMA (mismo
               criterio que el JSONL de csnloc), no la
               primera: la primera suele ser una solucion parcial y con ella los
               refinadores se quedan sin fases utiles. */
            in = 1;
            n = 0;
            if (outn) out[0] = '\0';
        } else if (in && strstr(line, "--- fin HYP2000ARC evento")) {
            in = 0;
            have = (n > 0);
        } else if (in) {
            if (n + len + 1 < outn) {
                memcpy(out + n, line, len);
                n += len;
                out[n++] = '\n';
                out[n] = '\0';
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    return have ? 0 : -1;
}

int csnhypodbp_confirmation_arc(const CsnhypodbpSolution *sol, char *out,
                                size_t outn)
{
    if (!sol || !out)
        return -1;
    /* La version es el campo de 4 caracteres del ARC (y el sufijo de
       `origin_id`): sin ella la confirmacion no se puede identificar. */
    if (sol->version == 0 || sol->version > 9999u)
        return -1;
    if (sol->qid <= 0)
        return -1;
    return csnhypodbp_arc_build(sol, 1, out, outn);
}

/* Valor de "key" dentro del objeto JSON [obj,end): copia el contenido de un
 * string o el token de un numero/booleano. Devuelve 1 si lo encontro. */
static int json_get(const char *obj, const char *end, const char *key,
                    char *out, size_t outn)
{
    size_t klen = strlen(key);
    const char *p = obj;

    if (!outn) return 0;
    out[0] = '\0';
    while (p < end) {
        const char *c, *q;
        size_t n;

        p = memchr(p, '"', (size_t)(end - p));
        if (!p) return 0;
        if ((size_t)(end - p) < klen + 3 ||
            strncmp(p + 1, key, klen) != 0 || p[1 + klen] != '"') {
            p++;
            continue;
        }
        c = p + klen + 2;
        while (c < end && (*c == ' ' || *c == '\t')) c++;
        if (c >= end || *c != ':') { p++; continue; }
        c++;
        while (c < end && (*c == ' ' || *c == '\t')) c++;
        if (c < end && *c == '"') {
            q = memchr(c + 1, '"', (size_t)(end - (c + 1)));
            if (!q) return 0;
            n = (size_t)(q - (c + 1));
            if (n >= outn) n = outn - 1;
            memcpy(out, c + 1, n);
            out[n] = '\0';
            return 1;
        }
        for (q = c; q < end && *q != ',' && *q != '}' && *q != ']' &&
                    *q != '\n' && *q != '\r' && *q != ' '; q++)
            ;
        n = (size_t)(q - c);
        if (n >= outn) n = outn - 1;
        memcpy(out, c, n);
        out[n] = '\0';
        return 1;
    }
    return 0;
}

int csnhypodbp_sol_apply_jsonl(CsnhypodbpSolution *sol, const char *jsonl)
{
    const char *p, *end;
    int applied = 0;

    if (!sol || !jsonl) return 0;
    end = jsonl + strlen(jsonl);

    /* Primer array "phases" (csnloc emite un evento por linea; el ARC que se
       extrae del log es el del primero). */
    p = strstr(jsonl, "\"phases\"");
    if (!p) return 0;
    p = strchr(p, '[');
    if (!p) return 0;

    for (p++; p < end; ) {
        const char *ob = memchr(p, '{', (size_t)(end - p));
        const char *oe, *nx;
        char sta[16], chan[16], ph[8], rs[32];
        int i;

        if (!ob) break;
        nx = memchr(ob, ']', (size_t)(end - ob));
        oe = memchr(ob, '}', (size_t)(end - ob));
        if (!oe || (nx && nx < oe)) break;

        if (json_get(ob, oe, "sta", sta, sizeof(sta)) &&
            json_get(ob, oe, "phase", ph, sizeof(ph)) &&
            json_get(ob, oe, "residual", rs, sizeof(rs)) &&
            rs[0] && strncmp(rs, "null", 4) != 0) {
            json_get(ob, oe, "chan", chan, sizeof(chan));
            for (i = 0; i < sol->npicks; i++) {
                CsnhypodbpPick *pk = &sol->picks[i];
                if (strcmp(pk->sta, sta) != 0) continue;
                if (pk->phase != ph[0]) continue;
                if (chan[0] && pk->chan[0] && strcmp(pk->chan, chan) != 0) continue;
                /* El JSONL es el residual de ESTA corrida: manda siempre (las
                   picadas que se envian al localizador van sin residual). */
                pk->residual = strtod(rs, NULL);
                applied++;
                break;
            }
        }
        p = oe + 1;
    }
    return applied;
}

static double json_num(const char *json, const char *key, int *found){
    char pat[32];
    const char *p;
    if (found) *found = 0;
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    p = strstr(json, pat);
    if (!p) return 0.0;
    p += strlen(pat);
    if (strncmp(p, "null", 4) == 0) return 0.0;
    if (found) *found = 1;
    return atof(p);
}

/* Corrida de SOLO magnitudes: hypos + trace -> csnmags con las ventanas ajustadas
   a mano por estacion (clave `WindowOverridesFile`). NO localiza: deja la
   solucion como esta y solo recalcula las magnitudes. `kind_mask` elige que
   magnitudes llevan ventana ajustada (bit 0=ML, 1=Mwp, 2=Mb, 3=Ms; 0xF = las
   cuatro). Devuelve 0 si OK. */
/* Primera linea con contenido de un buffer de stderr (para el mensaje de error). */
static int mag_ovr_filtered(const CsnhypodbpMagOvrRow *in, int nin,
                            unsigned kind_mask,
                            CsnhypodbpMagOvrRow *out, int max)
{
    int i, n = 0;

    if (!in || nin <= 0 || !out || max <= 0) return 0;
    for (i = 0; i < nin && n < max; i++) {
        if (in[i].kind < 0 || in[i].kind >= CSNHYPODBP_MAGMARKS_KIND) continue;
        if (kind_mask != 0u && !(kind_mask & (1u << in[i].kind))) continue;
        out[n++] = in[i];
    }
    return n;
}

static void first_line_str(const char *txt, char *out, size_t outn)
{
    const char *p = txt;

    if (out && outn) out[0] = '\0';
    if (!txt || !out || outn == 0) return;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t l = eol ? (size_t)(eol - p) : strlen(p);
        while (l > 0 && (p[l - 1] == '\r' || p[l - 1] == ' ')) l--;
        if (l > 0) {
            if (l >= outn) l = outn - 1;
            memcpy(out, p, l);
            out[l] = '\0';
            return;
        }
        if (!eol) break;
        p = eol + 1;
    }
}

/* Formatea las picadas TYPE_PICK_SCNL en un buffer en memoria (sin picks.txt). */
static char *format_picks_mem(int type, int mod, int inst,
                              const CsnhypodbpSolution *base,
                              const CsnhypodbpManualPick *mp, int nmp,
                              size_t *len_out)
{
    int total = (base ? base->npicks : 0) + (nmp > 0 ? nmp : 0);
    size_t cap = (size_t)(total > 0 ? total : 1) * 160 + 64;
    char *buf = (char *)malloc(cap);
    size_t off = 0;
    unsigned char seq = 0;
    char ts[32];
    int i;

    if (!buf) return NULL;
    buf[0] = '\0';
    if (base) {
        for (i = 0; i < base->npicks; i++) {
            const CsnhypodbpPick *pk = &base->picks[i];
            int w;
            fmt_pick_time(ts, sizeof(ts), pk->t_pick);
            w = snprintf(buf + off, cap - off,
                         "%d %d %d %d %s.%s.%s.%s ?0 %s 0 0 0 %c %c\n",
                         type, mod, inst, seq++, pk->sta, pk->chan,
                         pk->net[0] ? pk->net : "--", pk->loc[0] ? pk->loc : "--",
                         ts, pk->phase, pk->manual ? 'M' : 'A');
            if (w > 0 && (size_t)w < cap - off) off += (size_t)w;
        }
    }
    for (i = 0; i < nmp; i++) {
        const char *mnet = "--", *mloc = "--";
        int k, w;
        for (k = 0; base && k < base->npicks; k++) {
            if (strcmp(base->picks[k].sta, mp[i].sta) == 0) {
                if (base->picks[k].net[0]) mnet = base->picks[k].net;
                if (base->picks[k].loc[0]) mloc = base->picks[k].loc;
                break;
            }
        }
        fmt_pick_time(ts, sizeof(ts), mp[i].t);
        w = snprintf(buf + off, cap - off,
                     "%d %d %d %d %s.%s.%s.%s ?0 %s 0 0 0 %c M\n",
                     type, mod, inst, seq++, mp[i].sta, mp[i].chan, mnet, mloc,
                     ts, mp[i].phase);
        if (w > 0 && (size_t)w < cap - off) off += (size_t)w;
    }
    if (len_out) *len_out = off;
    return buf;
}

/* Construye en memoria el payload completo (OVR + HYPO + TRACES binarios) para
 * `csnmags --pipe`, sin escribir ningun archivo temporal en /tmp. */
static uint8_t *build_mag_pipe_payload(const CsnhypodbpSolution *sol,
                                       const CsnhypodbpTrace *trace, int ntr,
                                       const CsnhypodbpMagOvrRow *ovr, int novr,
                                       size_t *total_out)
{
    size_t trace_bytes = 0, text_cap, off = 0, total_cap;
    uint8_t *buf;
    int i, k, w;

    if (!sol) return NULL;
    for (i = 0; i < ntr; i++) {
        if (trace[i].nsamp <= 0 || !trace[i].samples || trace[i].rate <= 0.0)
            continue;
        trace_bytes += sizeof(TRACE2_HEADER) +
                       (size_t)trace[i].nsamp * sizeof(int32_t);
    }

    text_cap = (size_t)(novr > 0 ? novr : 0) * 96 +
               (size_t)(sol->npicks > 0 ? sol->npicks : 1) * 160 + 1024;
    total_cap = text_cap + trace_bytes;
    buf = (uint8_t *)malloc(total_cap);
    if (!buf) return NULL;

    for (i = 0; i < novr; i++) {
        w = snprintf((char *)buf + off, text_cap - off,
                     "OVR %s %d %.6f %.6f\n",
                     ovr[i].sta, ovr[i].kind, ovr[i].t0, ovr[i].t1);
        if (w > 0 && (size_t)w < text_cap - off) off += (size_t)w;
    }

    w = snprintf((char *)buf + off, text_cap - off,
                 "HYPO {\"event\":\"%010d\",\"id\":%d,\"version\":%u,\"t0\":%.3f,"
                 "\"lat\":%.4f,\"lon\":%.4f,\"depth_km\":%.1f,\"nphases\":%d,"
                 "\"rms_sec\":%.3f,\"phases\":[",
                 sol->qid, sol->qid, sol->version, sol->otime,
                 sol->lat, sol->lon, sol->depth, sol->nph, sol->rms);
    if (w > 0 && (size_t)w < text_cap - off) off += (size_t)w;

    for (i = 0; i < sol->npicks; i++) {
        const CsnhypodbpPick *pk = &sol->picks[i];
        char net[16] = "", loc[16] = "", chan[16] = "";

        snprintf(net, sizeof(net), "%s", pk->net);
        snprintf(loc, sizeof(loc), "%s", pk->loc);
        snprintf(chan, sizeof(chan), "%s", pk->chan);
        for (k = 0; k < ntr; k++) {
            if (strcmp(trace[k].sta, pk->sta) != 0) continue;
            if (chan[0] && strcmp(trace[k].chan, chan) != 0) continue;
            if (!chan[0]) snprintf(chan, sizeof(chan), "%s", trace[k].chan);
            if (!net[0] || strcmp(net, "--") == 0)
                snprintf(net, sizeof(net), "%s", trace[k].net);
            if (!loc[0] || strcmp(loc, "--") == 0)
                snprintf(loc, sizeof(loc), "%s", trace[k].loc);
            break;
        }
        if (!net[0]) snprintf(net, sizeof(net), "%s", "--");
        if (!loc[0]) snprintf(loc, sizeof(loc), "%s", "--");
        w = snprintf((char *)buf + off, text_cap - off,
                     "%s{\"sta\":\"%s\",\"net\":\"%s\",\"chan\":\"%s\","
                     "\"loc\":\"%s\",\"phase\":\"%c\",\"t_epoch\":%.3f}",
                     i ? "," : "", pk->sta, net, chan, loc,
                     pk->phase, pk->t_pick);
        if (w > 0 && (size_t)w < text_cap - off) off += (size_t)w;
    }

    w = snprintf((char *)buf + off, text_cap - off,
                 "]}\nTRACES %llu\n", (unsigned long long)trace_bytes);
    if (w > 0 && (size_t)w < text_cap - off) off += (size_t)w;

    for (i = 0; i < ntr; i++) {
        TRACE2_HEADER h;
        int32_t *dst;
        long s;
        if (trace[i].nsamp <= 0 || !trace[i].samples || trace[i].rate <= 0.0)
            continue;
        memset(&h, 0, sizeof(h));
        h.nsamp     = (int)trace[i].nsamp;
        h.starttime = trace[i].oldest;
        h.endtime   = trace[i].oldest + (double)(trace[i].nsamp - 1) / trace[i].rate;
        h.samprate  = trace[i].rate;
        snprintf(h.sta, sizeof(h.sta), "%s", trace[i].sta);
        snprintf(h.net, sizeof(h.net), "%s", trace[i].net);
        snprintf(h.chan, sizeof(h.chan), "%s", trace[i].chan);
        snprintf(h.loc, sizeof(h.loc), "%s", trace[i].loc);
        h.version[0] = '2'; h.version[1] = '0';
        h.datatype[0] = 'i'; h.datatype[1] = '4'; h.datatype[2] = '\0';
        memcpy(buf + off, &h, sizeof(h));
        off += sizeof(h);
        dst = (int32_t *)(buf + off);
        for (s = 0; s < trace[i].nsamp; s++)
            dst[s] = (trace[i].samples[s] == INT32_MAX) ? 0 : trace[i].samples[s];
        off += (size_t)trace[i].nsamp * sizeof(int32_t);
    }

    if (total_out) *total_out = off;
    return buf;
}

int csnhypodbp_mag_result_ok(const CsnhypodbpMagOut *mag, unsigned kind_mask)
{
    if (!mag) return 0;
    if (kind_mask == 0u) kind_mask = (1u << CSNHYPODBP_MAGMARKS_KIND) - 1u;
    if ((kind_mask & 1u) && mag->ml[0])  return 1;
    if ((kind_mask & 2u) && mag->mwp[0]) return 1;
    if ((kind_mask & 4u) && mag->mb[0])  return 1;
    if ((kind_mask & 8u) && mag->ms[0])  return 1;
    return 0;
}

int csnhypodbp_mag_run_ex(const char *ew_params, const char *ew_home,
                          const char *ew_version, const char *mag_cfg_file,
                          const int gate_on[4], const double gate_min[4],
                          const double gate_max[4],
                          const CsnhypodbpSolution *base,
                          const CsnhypodbpTrace *trace, int ntr,
                          const CsnhypodbpMagOvrRow *ovr, int novr,
                          unsigned kind_mask,
                          CsnhypodbpMagOut *mag, char *err, size_t errlen)
{
    CsnhypodbpMagOvrRow rows[CSNHYPODBP_MAGMARKS_MAX];
    char mags_bin[512], cfg_path[600], out_buf[262144], err_buf[4096], runerr[256];
    char gkind[4][8], gmin[4][32], gmax[4][32];
    char *argv[24];
    int argc = 0, novr_used = 0, k, rc;
    size_t pay_len = 0;
    uint8_t *payload;

    if (err && errlen) err[0] = '\0';
    if (mag) memset(mag, 0, sizeof(*mag));
    if (!base || !trace || ntr <= 0) {
        if (err) snprintf(err, errlen, "no hay trazas para calcular magnitudes");
        return -1;
    }
    if (base->npicks <= 0) {
        if (err) snprintf(err, errlen, "sin picadas para el calculo (revisa la tabla "
                                       "de Ondas y los filtros A/M/Teo)");
        return -1;
    }
    if (!ew_params || !ew_params[0]) {
        if (err) snprintf(err, errlen, "EW_PARAMS sin definir");
        return -1;
    }

    snprintf(mags_bin, sizeof(mags_bin), "%s/%s/bin/csnmags",
             ew_home ? ew_home : "", ew_version ? ew_version : "");
    if (mag_cfg_file && mag_cfg_file[0]) {
        if (mag_cfg_file[0] == '/')
            snprintf(cfg_path, sizeof(cfg_path), "%s", mag_cfg_file);
        else
            snprintf(cfg_path, sizeof(cfg_path), "%s/%s", ew_params, mag_cfg_file);
    } else {
        snprintf(cfg_path, sizeof(cfg_path), "%s/csnmags.d", ew_params);
    }

    novr_used = mag_ovr_filtered(ovr, novr, kind_mask, rows,
                                 CSNHYPODBP_MAGMARKS_MAX);
    payload = build_mag_pipe_payload(base, trace, ntr, rows, novr_used,
                                     &pay_len);
    if (!payload) {
        if (err) snprintf(err, errlen, "sin memoria para payload de csnmags");
        return -1;
    }

    argv[argc++] = mags_bin;
    argv[argc++] = cfg_path;
    argv[argc++] = "--pipe";
    if (gate_on && gate_min && gate_max) {
        for (k = 0; k < 4; k++) {
            if (!gate_on[k]) continue;
            snprintf(gkind[k], sizeof(gkind[k]), "%d", k);
            snprintf(gmin[k], sizeof(gmin[k]), "%.4f", gate_min[k]);
            snprintf(gmax[k], sizeof(gmax[k]), "%.4f", gate_max[k]);
            argv[argc++] = "--gate";
            argv[argc++] = gkind[k];
            argv[argc++] = gmin[k];
            argv[argc++] = gmax[k];
        }
    }
    argv[argc] = NULL;

    rc = run_pipe(ew_params, argv, payload, pay_len,
                  out_buf, sizeof(out_buf), err_buf, sizeof(err_buf),
                  0, NULL, runerr, sizeof(runerr));
    free(payload);

    if (rc == 0 && out_buf[0]) {
        csnhypodbp_mag_parse(out_buf, mag);
        if (csnhypodbp_mag_result_ok(mag, kind_mask))
            return 0;
        if (err) {
            char e1[160];
            first_line_str(err_buf, e1, sizeof(e1));
            snprintf(err, errlen, "csnmags no calculo las magnitudes pedidas%s%s",
                     e1[0] ? ": " : "", e1);
        }
        return -1;
    }
    if (err) {
        char e1[160];
        first_line_str(err_buf, e1, sizeof(e1));
        snprintf(err, errlen, "csnmags fallo (rc=%d)%s%s",
                 rc, e1[0] ? ": " : "", e1[0] ? e1 : runerr);
    }
    return -1;
}

int csnhypodbp_mag_run(const char *ew_params, const char *ew_home, const char *ew_version,
                       const char *tmp_root,
                       const CsnhypodbpSolution *base,
                       const CsnhypodbpTrace *trace, int ntr,
                       const CsnhypodbpMagOvrRow *ovr, int novr, unsigned kind_mask,
                       CsnhypodbpMagOut *mag, char *err, size_t errlen)
{
    (void)tmp_root;
    return csnhypodbp_mag_run_ex(ew_params, ew_home, ew_version, NULL,
                                 NULL, NULL, NULL,
                                 base, trace, ntr, ovr, novr, kind_mask,
                                 mag, err, errlen);
}

int csnhypodbp_mag_parse(const char *json, CsnhypodbpMagOut *mag)
{
    struct { const char *name; char *dst; } m[4];
    const char *st, *end;
    int i;
    if (!json || !mag) return -1;
    memset(mag, 0, sizeof(*mag));
    m[0].name = "ML";  m[0].dst = mag->ml;
    m[1].name = "Mwp"; m[1].dst = mag->mwp;
    m[2].name = "Mb";  m[2].dst = mag->mb;
    m[3].name = "Ms";  m[3].dst = mag->ms;
    for (i = 0; i < 4; i++) {
        char nkey[32];
        int has = 0, nsta = 0;
        double v = json_num(json, m[i].name, &has);
        if (!has || v <= 0.0) { m[i].dst[0] = '\0'; continue; }
        snprintf(nkey, sizeof(nkey), "n%s", m[i].name);
        nsta = (int)json_num(json, nkey, NULL);
        snprintf(m[i].dst, CSNHYPODBP_MAG_MAX, "%.1f-%d", v, nsta);
    }

    end = json + strlen(json);
    st = strstr(json, "\"stations\"");
    if (st) {
        const char *p = strchr(st, '[');
        while (p && p < end && mag->nsta_readings < CSNHYPODBP_MAG_STA_MAX) {
            const char *ob = memchr(p, '{', (size_t)(end - p));
            const char *nx, *oe;
            char kstr[8], sta[16], net[16], chan[16], loc[16], astr[32], mstr[32];

            if (!ob) break;
            nx = memchr(p, ']', (size_t)(end - p));
            if (nx && nx < ob) break;
            oe = memchr(ob, '}', (size_t)(end - ob));
            if (!oe || (nx && nx < oe)) break;

            if (json_get(ob, oe, "kind", kstr, sizeof(kstr)) &&
                json_get(ob, oe, "sta",  sta,  sizeof(sta))  &&
                json_get(ob, oe, "mag",  mstr, sizeof(mstr))) {
                CsnhypodbpMagStaReading *sr =
                    &mag->sta_readings[mag->nsta_readings++];
                memset(sr, 0, sizeof(*sr));
                sr->kind = atoi(kstr);
                snprintf(sr->sta, sizeof(sr->sta), "%s", sta);
                if (json_get(ob, oe, "net", net, sizeof(net)))
                    snprintf(sr->net, sizeof(sr->net), "%s", net);
                if (json_get(ob, oe, "chan", chan, sizeof(chan)))
                    snprintf(sr->chan, sizeof(sr->chan), "%s", chan);
                if (json_get(ob, oe, "loc", loc, sizeof(loc)))
                    snprintf(sr->loc, sizeof(sr->loc), "%s", loc);
                if (json_get(ob, oe, "amp", astr, sizeof(astr)))
                    sr->amp = strtod(astr, NULL);
                sr->mag = strtod(mstr, NULL);
            }
            p = oe + 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Persistencia de soluciones manuales                                 */
/* ------------------------------------------------------------------ */
int csnhypodbp_manual_state_save(const char *path, const CsnhypodbpSolution *sol,
                                 const CsnhypodbpMagOut *mag)
{
    char lines[256][4096];
    char dir[1024];
    char *slash;
    int n = 0, i;
    FILE *fp;
    if (!path || !sol) return -1;
    /* El estado manual vive en la carpeta PROPIA de la GUI (p. ej.
       ../csnhypodbp/csnhypodbp_manual.events), que no se versiona: la creamos si
       falta (el .d no garantiza que exista). */
    snprintf(dir, sizeof(dir), "%s", path);
    slash = strrchr(dir, '/');
    if (slash != NULL) { *slash = '\0'; mkdir_p(dir); }
    fp = fopen(path, "r");
    if (fp) {
        while (n < 256 && fgets(lines[n], sizeof(lines[n]), fp)) n++;
        fclose(fp);
    }
    fp = fopen(path, "w");
    if (!fp) return -1;
    for (i = 0; i < n; i++) {
        if (atoi(lines[i]) == sol->qid) continue;   /* reemplaza por qid */
        fputs(lines[i], fp);
    }
    fprintf(fp, "%d|%u|%.3f|%.4f|%.4f|%.2f|%.3f|%d|%s|%s|%s|%s|%d",
            sol->qid, sol->version, sol->otime, sol->lat, sol->lon, sol->depth, sol->rms,
            sol->nph, mag ? mag->ml : "", mag ? mag->mwp : "", mag ? mag->mb : "",
            mag ? mag->ms : "", sol->npicks);
    for (i = 0; i < sol->npicks; i++)
        fprintf(fp, "|%s:%s:%s:%s:%c:%.3f", sol->picks[i].sta, sol->picks[i].chan,
                sol->picks[i].net, sol->picks[i].loc,
                sol->picks[i].phase, sol->picks[i].t_pick);
    fprintf(fp, "\n");
    fclose(fp);
    return 0;
}

/* Separa un token de picada persistido. Formato nuevo
 * "sta:chan:net:loc:phase:t"; formato viejo "sta:chan:phase:t" (net/loc quedan
 * vacios y los completa la metadata de la estacion al armar la tabla).
 * Devuelve 1 si pudo parsearlo. */
static int parse_pick_tok(const char *tok, CsnhypodbpPick *pk)
{
    char buf[128];
    char *f[6];
    int nf = 0;
    char *p;

    snprintf(buf, sizeof(buf), "%s", tok);
    p = buf;
    while (nf < 6) {
        char *c;
        f[nf++] = p;
        c = strchr(p, ':');
        if (!c) break;
        *c = '\0';
        p = c + 1;
    }
    memset(pk, 0, sizeof(*pk));
    if (nf == 6) {
        snprintf(pk->sta,  sizeof(pk->sta),  "%s", f[0]);
        snprintf(pk->chan, sizeof(pk->chan), "%s", f[1]);
        snprintf(pk->net,  sizeof(pk->net),  "%s", f[2]);
        snprintf(pk->loc,  sizeof(pk->loc),  "%s", f[3]);
        pk->phase  = f[4][0];
        pk->t_pick = atof(f[5]);
    } else if (nf == 4) {
        snprintf(pk->sta,  sizeof(pk->sta),  "%s", f[0]);
        snprintf(pk->chan, sizeof(pk->chan), "%s", f[1]);
        pk->phase  = f[2][0];
        pk->t_pick = atof(f[3]);
    } else {
        return 0;
    }
    return (pk->phase == 'P' || pk->phase == 'S') ? 1 : 0;
}

int csnhypodbp_manual_state_load(const char *path, CsnhypodbpSolution *out,
                                 CsnhypodbpMagOut *magout, int max)
{
    FILE *fp = fopen(path, "r");
    char line[8192];
    int n = 0;
    if (!fp) return 0;
    while (n < max && fgets(line, sizeof(line), fp)) {
        char *fields[80];
        int nf = 0, i, np = 0;
        char *p = line;
        CsnhypodbpSolution *s = &out[n];
        CsnhypodbpMagOut *m = magout ? &magout[n] : NULL;

        /* Separa por '|' preservando campos vacios. */
        while (nf < 80) {
            char *bar;
            fields[nf++] = p;
            bar = strchr(p, '|');
            if (!bar) break;
            *bar = '\0';
            p = bar + 1;
        }
        if (nf > 0) { char *nl = strchr(fields[nf - 1], '\n'); if (nl) *nl = '\0'; }

        memset(s, 0, sizeof(*s));
        if (m) memset(m, 0, sizeof(*m));
        for (i = 0; i < nf; i++) {
            const char *tok = fields[i];
            switch (i) {
            case 0: s->qid = atoi(tok); break;
            case 1: s->version = (unsigned)atoi(tok); break;
            case 2: s->otime = atof(tok); break;
            case 3: s->lat = atof(tok); break;
            case 4: s->lon = atof(tok); break;
            case 5: s->depth = atof(tok); break;
            case 6: s->rms = atof(tok); break;
            case 7: s->nph = atoi(tok); break;
            case 8: if (m) snprintf(m->ml, CSNHYPODBP_MAG_MAX, "%s", tok); break;
            case 9: if (m) snprintf(m->mwp, CSNHYPODBP_MAG_MAX, "%s", tok); break;
            case 10: if (m) snprintf(m->mb, CSNHYPODBP_MAG_MAX, "%s", tok); break;
            case 11: if (m) snprintf(m->ms, CSNHYPODBP_MAG_MAX, "%s", tok); break;
            case 12: break;   /* npicks declarado: se recuenta al parsear */
            default:
                if (i >= 13 && np < CSNHYPODBP_MAX_PICKS) {
                    if (parse_pick_tok(tok, &s->picks[np])) np++;
                }
                break;
            }
        }
        s->npicks = np;
        s->manual = 1;
        s->mod = 0;
        n++;
    }
    fclose(fp);
    return n;
}

/* ------------------------------------------------------------------ */
/* Orquestador                                                         */
/* ------------------------------------------------------------------ */
void csnhypodbp_locate_identity(const CsnhypodbpSolution *base,
                                const CsnhypodbpLocator *sel,
                                CsnhypodbpSolution *out)
{
    if (!out) return;
    out->mod = csnhypodbp_locator_mod(sel);
    if (!base) return;
    if (out->qid <= 0) out->qid = base->qid;
    if (out->version == 0) out->version = base->version;
}

int csnhypodbp_locate_run_ex(const CsnhypodbpLocator *list, int nlist,
                             const char *selected,
                             const char *ew_params, const char *ew_home,
                             const char *ew_version, const char *mag_cfg_file,
                             const int gate_on[4], const double gate_min[4],
                             const double gate_max[4],
                             const CsnhypodbpSolution *base,
                             const CsnhypodbpManualPick *mp, int nmp,
                             const CsnhypodbpTrace *trace, int ntr,
                             const CsnhypodbpMagOvrRow *ovr, int novr,
                             unsigned kind_mask, double fix_depth_km,
                             int timeout_sec,
                             CsnhypodbpLocateStageFn on_stage, void *stage_ud,
                             volatile int *cancel,
                             CsnhypodbpSolution *out, CsnhypodbpMagOut *mag,
                             char *err, size_t errlen)
{
    char workdir[600] = "", workdir_abs[600] = "";
    char buf[524288], errbuf[4096], fix_str[32], runerr[256];
    const CsnhypodbpLocator *csn, *sel;
    char csn_bin[512], csn_cfg[512], sel_bin[512], sel_cfg[512];
    int rc, have_workdir = 0, direct = 0;
    char *arcp;

    if (err && errlen) err[0] = '\0';
    if (!out || !base) {
        if (err) snprintf(err, errlen, "argumentos invalidos");
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (mag) memset(mag, 0, sizeof(*mag));

    csn = find_locator(list, nlist, "csnloc");
    sel = find_locator(list, nlist, selected);
    if (!csn) csn = sel;
    if (!sel) sel = csn;
    if (!csn) {
        if (err) snprintf(err, errlen, "no hay localizadores configurados");
        return -1;
    }

    csnhypodbp_locator_resolve(csn, ew_home, ew_version, ew_params,
                               csn_bin, sizeof(csn_bin), csn_cfg, sizeof(csn_cfg));
    csnhypodbp_locator_resolve(sel, ew_home, ew_version, ew_params,
                               sel_bin, sizeof(sel_bin), sel_cfg, sizeof(sel_cfg));
    direct = (strcmp(sel->name, "csnloc") != 0);

    /* WorkDir aislado SOLO para los motores externos de terceros
       (Fortran HYPOINVERSE arcIn/arcOut y NonLinLoc obs.nll/OutRoot). */
    if (direct) {
        const char *wb;

        snprintf(workdir_abs, sizeof(workdir_abs), "%s/../%s_run_XXXXXX",
                 ew_params ? ew_params : ".", sel->name);
        if (!mkdtemp(workdir_abs)) {
            if (err) snprintf(err, errlen, "no creo el WorkDir de %s", sel->name);
            goto fail;
        }
        have_workdir = 1;
        wb = strrchr(workdir_abs, '/');
        wb = wb ? wb + 1 : workdir_abs;
        snprintf(workdir, sizeof(workdir), "../%s", wb);
        if (strcmp(sel->name, "nlloc_ring") == 0) {
            char locdir[700];
            snprintf(locdir, sizeof(locdir), "%s/loc", workdir_abs);
            if (mkdir_p(locdir) != 0) {
                if (err) snprintf(err, errlen, "no creo el OutRoot de %s", sel->name);
                goto fail;
            }
        }
    }

    {
        int i, malos = 0;
        for (i = 0; i < base->npicks; i++) {
            if (!base->picks[i].sta[0] || !base->picks[i].chan[0] ||
                !base->picks[i].net[0])
                malos++;
        }
        if (malos) {
            if (err)
                snprintf(err, errlen,
                         "%d de %d picadas sin canal o sin red: el ARC de la solucion base los perdio",
                         malos, base->npicks);
            goto fail;
        }
    }

    if (direct) {
        CsnhypodbpSolution seed = *base;
        seed.nph = seed.npicks;
        seed.rms = 0.0;
        seed.gap = 0;
        if (csnhypodbp_arc_build(&seed, seed.manual, buf, sizeof(buf)) != 0) {
            if (err) snprintf(err, errlen, "no construyo el ARC desde la solucion");
            goto fail;
        }
    } else {
        /* csnloc offline por pipes (stdin -> stdout JSONL+ARC, cero archivos en /tmp) */
        size_t plen = 0;
        char *picks_mem = format_picks_mem(8, 0, 0, base, mp, nmp, &plen);
        char *argv_csn[10];
        int ac = 0;

        if (!picks_mem) {
            if (err) snprintf(err, errlen, "sin memoria para picadas");
            goto fail;
        }
        argv_csn[ac++] = csn_bin;
        argv_csn[ac++] = csn_cfg;
        argv_csn[ac++] = "-";
        argv_csn[ac++] = "--no-log";
        argv_csn[ac++] = "--emit-arc";
        if (fix_depth_km >= 0.0) {
            snprintf(fix_str, sizeof(fix_str), "%.3f", fix_depth_km);
            argv_csn[ac++] = "--fixed-depth";
            argv_csn[ac++] = fix_str;
        }
        argv_csn[ac] = NULL;

        rc = run_pipe(ew_params, argv_csn, picks_mem, plen,
                      buf, sizeof(buf), errbuf, sizeof(errbuf),
                      timeout_sec, cancel, runerr, sizeof(runerr));
        free(picks_mem);
        if (rc == -2 || rc == -3) {
            if (err) snprintf(err, errlen, "csnloc offline: %s", runerr);
            goto fail;
        }
        if (rc != 0) {
            if (err) snprintf(err, errlen, "csnloc offline fallo: %s",
                              errbuf[0] ? errbuf : runerr);
            goto fail;
        }
        {
            char arc_extracted[65536];
            if (csnhypodbp_arc_extract(buf, arc_extracted,
                                       sizeof(arc_extracted)) != 0) {
                if (err) snprintf(err, errlen, "csnloc no emitio ARC");
                goto fail;
            }
            if (csnhypodbp_parse_solution(arc_extracted, strlen(arc_extracted),
                                          0, out) != 0) {
                if (err) snprintf(err, errlen, "no parseo el ARC de csnloc");
                goto fail;
            }
            csnhypodbp_sol_apply_jsonl(out, buf);
            snprintf(buf, sizeof(buf), "%s", arc_extracted);
        }
        csnhypodbp_locate_identity(base, sel, out);
        if (base->qid > 0) {
            out->qid = base->qid;
            out->version = base->version;
        }
        if (on_stage) on_stage(out, stage_ud);
    }

    /* Refinador por pipes (stdin ARC -> stdout ARC, sin event.arc ni <ref>.d temporal) */
    if (direct) {
        char *argv_ref[12];
        char ref_out[65536];
        int ac = 0;

        argv_ref[ac++] = sel_bin;
        argv_ref[ac++] = sel_cfg;
        argv_ref[ac++] = "-";
        argv_ref[ac++] = "--no-log";
        if (have_workdir) {
            argv_ref[ac++] = "--workdir";
            argv_ref[ac++] = workdir;
        }
        if (fix_depth_km >= 0.0) {
            snprintf(fix_str, sizeof(fix_str), "%.3f", fix_depth_km);
            argv_ref[ac++] = "--fixed-depth";
            argv_ref[ac++] = fix_str;
        }
        argv_ref[ac] = NULL;

        rc = run_pipe(ew_params, argv_ref, buf, strlen(buf),
                      ref_out, sizeof(ref_out), errbuf, sizeof(errbuf),
                      timeout_sec, cancel, runerr, sizeof(runerr));
        if (rc == -2 || rc == -3) {
            if (err) snprintf(err, errlen, "%s: %s", sel->name, runerr);
            goto fail;
        }
        if (rc != 0) {
            if (err) snprintf(err, errlen, "%s fallo: %s", sel->name,
                              errbuf[0] ? errbuf : runerr);
            goto fail;
        }
        arcp = csnhypodbp_arc_skip_preamble(ref_out);
        if (!arcp || csnhypodbp_parse_solution(arcp, strlen(arcp), 0, out) != 0) {
            if (err) {
                size_t l = 0;
                snprintf(err, errlen, "%s: ARC invalido (stdout %.120s%s)",
                         sel->name, ref_out, strlen(ref_out) > 120 ? "..." : "");
                l = strlen(err);
                if (errbuf[0] && l + 3 < errlen)
                    snprintf(err + l, errlen - l, "; stderr: %.180s", errbuf);
            }
            goto fail;
        }
        csnhypodbp_locate_identity(base, sel, out);
    }

    /* Magnitud por pipes en memoria (`csnmags --pipe`, cero archivos en /tmp) */
    if (ntr > 0 && trace && mag) {
        CsnhypodbpSolution magsol = *out;
        int i, n = 0;
        magsol.npicks = 0;
        for (i = 0; i < base->npicks && n < CSNHYPODBP_MAX_PICKS; i++) {
            if (base->picks[i].phase != 'P') continue;
            magsol.picks[n++] = base->picks[i];
        }
        magsol.npicks = n;
        magsol.nph = n;
        if (n > 0) {
            (void)csnhypodbp_mag_run_ex(ew_params, ew_home, ew_version,
                                        mag_cfg_file,
                                        gate_on, gate_min, gate_max,
                                        &magsol, trace, ntr, ovr, novr,
                                        kind_mask, mag, NULL, 0);
        }
    }

    if (!g_keep_tmp && have_workdir)
        rm_tree(workdir_abs);
    return 0;

fail:
    if (g_keep_tmp) {
        if (err && errlen > 0 && have_workdir) {
            size_t l = strlen(err);
            if (l < errlen - 1)
                snprintf(err + l, errlen - l, " [workdir=%s]", workdir_abs);
        }
    } else if (have_workdir) {
        rm_tree(workdir_abs);
    }
    return -1;
}

int csnhypodbp_locate_run(const CsnhypodbpLocator *list, int nlist, const char *selected,
                          const char *ew_params, const char *ew_home, const char *ew_version,
                          const char *tmp_root,
                          const CsnhypodbpSolution *base,
                          const CsnhypodbpManualPick *mp, int nmp,
                          const CsnhypodbpTrace *trace, int ntr,
                          const CsnhypodbpMagOvrRow *ovr, int novr, unsigned kind_mask,
                          double fix_depth_km, int timeout_sec,
                          CsnhypodbpLocateStageFn on_stage, void *stage_ud,
                          volatile int *cancel,
                          CsnhypodbpSolution *out, CsnhypodbpMagOut *mag,
                          char *err, size_t errlen)
{
    (void)tmp_root;
    return csnhypodbp_locate_run_ex(list, nlist, selected,
                                    ew_params, ew_home, ew_version, NULL,
                                    NULL, NULL, NULL,
                                    base, mp, nmp, trace, ntr,
                                    ovr, novr, kind_mask,
                                    fix_depth_km, timeout_sec,
                                    on_stage, stage_ud, cancel,
                                    out, mag, err, errlen);
}
