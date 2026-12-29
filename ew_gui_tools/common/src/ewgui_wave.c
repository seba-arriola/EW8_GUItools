#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ewgui/wave.h"

#define EWGUI_CIRC_IDX(abs_val, size) \
    (int)(((abs_val) % (size) + (size)) % (size))

static int32_t wave_clamp_i32(double v)
{
    if (!isfinite(v))
        return 0;
    if (v >= 2147483646.0)
        return INT32_MAX - 1;
    if (v <= -2147483648.0)
        return INT32_MIN;
    return (int32_t)v;
}

static void zero_valid_samples(int32_t *buf, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        if (buf[k] != INT_MAX)
            buf[k] = 0;
    }
}

/* Aplica el filtro solicitado respetando Nyquist sin fabricar bandas falsas. */
static void apply_filter_nyquist_safe(int32_t *buf, size_t n, double rate,
                                      int type, double f1, double f2,
                                      int order, int zerophase)
{
    double nyq_limit = (rate * 0.5) * 0.98;

    if (type <= 0 || n == 0 || rate <= 0.0)
        return;

    if (type == 1) {
        if (f1 <= 0.0)
            return;
        if (f1 >= nyq_limit) {
            zero_valid_samples(buf, n);
            return;
        }
        if (zerophase)
            ewgui_filter_iir_zp(buf, n, rate, EW_FILTER_HP, f1, order);
        else
            ewgui_filter_iir(buf, n, rate, EW_FILTER_HP, f1, order);
    } else if (type == 2) {
        if (f1 <= 0.0 || f1 >= nyq_limit)
            return; /* corte por encima de Nyquist: pasa toda la banda */
        if (zerophase)
            ewgui_filter_iir_zp(buf, n, rate, EW_FILTER_LP, f1, order);
        else
            ewgui_filter_iir(buf, n, rate, EW_FILTER_LP, f1, order);
    } else if (type == 3) {
        if (f1 <= 0.0 || f2 <= 0.0 || f1 >= f2 || f1 >= nyq_limit) {
            zero_valid_samples(buf, n);
            return;
        }
        if (f2 >= nyq_limit) {
            /* Cota superior por encima de Nyquist: equivale a solo HP(f1). */
            if (zerophase)
                ewgui_filter_iir_zp(buf, n, rate, EW_FILTER_HP, f1, order);
            else
                ewgui_filter_iir(buf, n, rate, EW_FILTER_HP, f1, order);
        } else {
            if (zerophase)
                ewgui_filter_bandpass_zp(buf, n, rate, f1, f2, order);
            else
                ewgui_filter_bandpass(buf, n, rate, f1, f2, order);
        }
    }
}

/* Remueve el DC de cada tramo contiguo entre gaps (INT_MAX) por separado. */
static void demean_segments_inplace(int32_t *buf, size_t n)
{
    size_t i = 0;

    while (i < n) {
        if (buf[i] == INT_MAX) {
            i++;
            continue;
        }
        size_t s = i;
        double sum = 0.0;
        while (i < n && buf[i] != INT_MAX) {
            sum += (double)buf[i];
            i++;
        }
        size_t m = i - s;
        if (m > 0) {
            double mean = sum / (double)m;
            for (size_t k = s; k < i; k++)
                buf[k] = wave_clamp_i32((double)buf[k] - mean);
        }
    }
}

/* Remueve el DC global calculado sobre las muestras validas de [s0, s1). */
static void demean_range_inplace(int32_t *buf, size_t n, size_t s0, size_t s1)
{
    double sum = 0.0;
    size_t nv = 0;

    if (s0 > n)
        s0 = 0;
    if (s1 > n)
        s1 = n;
    for (size_t k = s0; k < s1; k++) {
        if (buf[k] != INT_MAX) {
            sum += (double)buf[k];
            nv++;
        }
    }
    if (nv == 0) {
        for (size_t k = 0; k < n; k++) {
            if (buf[k] != INT_MAX) {
                sum += (double)buf[k];
                nv++;
            }
        }
    }
    if (nv == 0)
        return;

    {
        double mean = sum / (double)nv;
        for (size_t k = 0; k < n; k++) {
            if (buf[k] != INT_MAX)
                buf[k] = wave_clamp_i32((double)buf[k] - mean);
        }
    }
}

static int cmp_double_asc(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;

    return (da > db) - (da < db);
}

/* --- EwGuiTrace: buffer crudo + vista filtrada --- */
struct EwGuiTrace {
    long     cap;
    long     len;
    double   rate;
    double   oldest;
    int32_t *raw;
    int32_t *filt;
};

EwGuiTrace *ewgui_trace_new(long capacity)
{
    EwGuiTrace *t;
    if (capacity <= 0)
        return NULL;
    t = calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    t->raw = malloc((size_t)capacity * sizeof(int32_t));
    t->filt = malloc((size_t)capacity * sizeof(int32_t));
    if (!t->raw || !t->filt) {
        free(t->raw);
        free(t->filt);
        free(t);
        return NULL;
    }
    t->cap = capacity;
    ewgui_trace_clear(t);
    return t;
}

void ewgui_trace_free(EwGuiTrace *t)
{
    if (!t)
        return;
    free(t->raw);
    free(t->filt);
    free(t);
}

void ewgui_trace_clear(EwGuiTrace *t)
{
    if (!t)
        return;
    for (long k = 0; k < t->cap; k++) {
        t->raw[k] = INT_MAX;
        t->filt[k] = INT_MAX;
    }
    t->len = 0;
    t->rate = 0.0;
    t->oldest = 0.0;
}

long ewgui_trace_capacity(const EwGuiTrace *t) { return t ? t->cap : 0; }
long ewgui_trace_length(const EwGuiTrace *t)   { return t ? t->len : 0; }
void ewgui_trace_set_length(EwGuiTrace *t, long n)
{
    if (!t) return;
    if (n < 0) n = 0;
    if (n > t->cap) n = t->cap;
    t->len = n;
}
double ewgui_trace_rate(const EwGuiTrace *t)   { return t ? t->rate : 0.0; }
void ewgui_trace_set_rate(EwGuiTrace *t, double rate) { if (t) t->rate = rate; }
double ewgui_trace_oldest(const EwGuiTrace *t) { return t ? t->oldest : 0.0; }
void ewgui_trace_set_oldest(EwGuiTrace *t, double t0) { if (t) t->oldest = t0; }

void ewgui_trace_set_span(EwGuiTrace *t, double oldest, double rate, long len)
{
    if (!t)
        return;
    t->oldest = oldest;
    t->rate = rate;
    ewgui_trace_set_length(t, len);
}

int32_t *ewgui_trace_raw(EwGuiTrace *t)      { return t ? t->raw : NULL; }
int32_t *ewgui_trace_filtered(EwGuiTrace *t) { return t ? t->filt : NULL; }

void ewgui_trace_finish(EwGuiTrace *t)
{
    if (!t || t->len <= 0 || t->rate <= 0.0)
        return;
    ewgui_interpolate_short_gaps(t->raw, (size_t)t->len, t->rate);
    t->len = (long)ewgui_find_data_end(t->raw, (size_t)t->len);
}

void ewgui_trace_filter(EwGuiTrace *t, const EwFilterParams *p)
{
    if (!t || t->len <= 0 || t->rate <= 0.0)
        return;

    ewgui_demean(t->raw, (size_t)t->len, t->filt);

    int type = p ? p->filter_type : 0;
    if (type == 0)
        return;

    apply_filter_nyquist_safe(t->filt, (size_t)t->len, t->rate, type,
                              p->f1, p->f2, p->order, p->zerophase != 0);
}

void ewgui_trace_cache_init(EwTraceCache *c)
{
    if (c)
        memset(c, 0, sizeof(*c));
}

void ewgui_trace_cache_free(EwTraceCache *c)
{
    if (!c)
        return;
    free(c->proc_buf);
    free(c->env_min);
    free(c->env_max);
    free(c->env_has);
    memset(c, 0, sizeof(*c));
}

void ewgui_trace_cache_invalidate(EwTraceCache *c)
{
    if (c)
        c->proc_valid = 0;
}

int ewgui_trace_envelope(const int32_t *circ, long circ_size,
                         int64_t last_abs_idx, double rate,
                         double t_end, double window_secs, double pad_secs,
                         int width, const EwFilterParams *p, EwTraceCache *c)
{
    if (!c || circ_size <= 0 || width <= 0)
        return -1;
    if (rate <= 0.0)
        rate = 20.0;

    double t_left = t_end - window_secs;
    double extract_start = t_left - pad_secs;
    int64_t abs_start = (int64_t)llround(extract_start * rate);
    int64_t abs_end   = (int64_t)llround(t_end * rate);
    int64_t span64    = abs_end - abs_start;

    if (span64 <= 0 || span64 > (int64_t)circ_size)
        return -1;
    long num_samps = (long)span64;

    long draw_start_idx = (long)llround(pad_secs * rate);
    if (draw_start_idx < 0 || draw_start_idx > num_samps)
        draw_start_idx = 0;

    int64_t real_end64 = last_abs_idx - abs_start + 1;
    long real_samps_end;
    if (real_end64 <= 0)
        real_samps_end = 0;
    else if (real_end64 > (int64_t)num_samps)
        real_samps_end = num_samps;
    else
        real_samps_end = (long)real_end64;

    EwFilterParams fp;
    if (p)
        fp = *p;
    else
        memset(&fp, 0, sizeof(fp));
    fp.zerophase = (fp.zerophase != 0);

    int cache_hit =
        c->proc_valid &&
        c->proc_abs_start == abs_start &&
        c->proc_abs_end == abs_end &&
        c->proc_params.filter_type == fp.filter_type &&
        c->proc_params.order == fp.order &&
        c->proc_params.f1 == fp.f1 &&
        c->proc_params.f2 == fp.f2 &&
        c->proc_params.zerophase == fp.zerophase;

    int32_t *trace_buf;
    int found_first = 0;

    if (!cache_hit) {
        if (c->proc_cap < num_samps) {
            int32_t *nb = realloc(c->proc_buf, (size_t)num_samps * sizeof(int32_t));
            if (!nb)
                return -1;
            c->proc_buf = nb;
            c->proc_cap = num_samps;
        }
        trace_buf = c->proc_buf;

        /* Extraccion al buffer lineal preservando INT_MAX en huecos reales. */
        for (long k = 0; k < num_samps; k++) {
            int64_t abs_k = abs_start + (int64_t)k;
            if (abs_k > last_abs_idx || abs_k < 0) {
                trace_buf[k] = INT_MAX;
            } else {
                int32_t v = circ[EWGUI_CIRC_IDX(abs_k, circ_size)];
                trace_buf[k] = v;
                if (v != INT_MAX)
                    found_first = 1;
            }
        }

        if (found_first) {
            /* Solo interpolar micro-huecos (< 0.5 s); los cortes reales de
             * telemetria quedan como INT_MAX (en blanco) sin lineas falsas. */
            ewgui_interpolate_short_gaps(trace_buf, (size_t)num_samps, rate);

            if (fp.filter_type != 0) {
                demean_segments_inplace(trace_buf, (size_t)num_samps);
                apply_filter_nyquist_safe(trace_buf, (size_t)num_samps, rate,
                                          fp.filter_type, fp.f1, fp.f2,
                                          fp.order, fp.zerophase);
            } else {
                demean_range_inplace(trace_buf, (size_t)num_samps,
                                     (size_t)draw_start_idx,
                                     (size_t)real_samps_end);
            }
        }

        c->proc_valid = 1;
        c->proc_found_first = found_first;
        c->proc_abs_start = abs_start;
        c->proc_abs_end = abs_end;
        c->proc_params = fp;
    } else {
        trace_buf = c->proc_buf;
        found_first = c->proc_found_first;
    }

    double raw_max = 0.0;
    int has_data = 0;
    for (long k = draw_start_idx; k < real_samps_end; k++) {
        if (trace_buf[k] == INT_MAX)
            continue;
        double abs_val = fabs((double)trace_buf[k]);
        if (abs_val > raw_max)
            raw_max = abs_val;
        has_data = 1;
    }
    c->env_found_first = found_first;

    /* Envolvente (min/max) por columna */
    if (c->env_cap < width) {
        int new_cap = width + 256;
        double *nmin = realloc(c->env_min, (size_t)new_cap * sizeof(double));
        double *nmax = realloc(c->env_max, (size_t)new_cap * sizeof(double));
        int *nhas = realloc(c->env_has, (size_t)new_cap * sizeof(int));
        if (!nmin || !nmax || !nhas) {
            if (nmin) free(nmin);
            if (nmax) free(nmax);
            if (nhas) free(nhas);
            c->env_valid = 0;
            return -1;
        }
        c->env_min = nmin;
        c->env_max = nmax;
        c->env_has = nhas;
        c->env_cap = new_cap;
    }
    c->env_width = width;

    int n_valid_cols = 0;
    if (found_first) {
        for (int px = 0; px < width; px++) {
            double px_t_start = t_left + ((double)px / (double)width) * window_secs;
            double px_t_end   = t_left + ((double)(px + 1) / (double)width) * window_secs;
            double u0 = (px_t_start - extract_start) * rate;
            double u1 = (px_t_end   - extract_start) * rate;

            long p_local_start = (long)llround(u0);
            long p_local_end   = (long)llround(u1);

            double p_min = 1e12, p_max = -1e12;
            int px_has = 0;

            if (p_local_end <= p_local_start) {
                /* Sub-muestra (< 1 muestra/px): interpolar entre muestras
                 * contiguas validas para no fragmentar la onda en puntos. */
                long k0 = (long)floor(u0);
                if (k0 >= 0 && k0 + 1 < real_samps_end &&
                    k0 + 1 < num_samps &&
                    trace_buf[k0] != INT_MAX && trace_buf[k0 + 1] != INT_MAX) {
                    double f0 = u0 - (double)k0;
                    double f1 = u1 - (double)k0;
                    if (f0 < 0.0) f0 = 0.0;
                    if (f0 > 1.0) f0 = 1.0;
                    if (f1 < 0.0) f1 = 0.0;
                    if (f1 > 1.0) f1 = 1.0;
                    double a = (double)trace_buf[k0];
                    double b = (double)trace_buf[k0 + 1];
                    double v0 = a + f0 * (b - a);
                    double v1 = a + f1 * (b - a);
                    p_min = (v0 < v1) ? v0 : v1;
                    p_max = (v0 > v1) ? v0 : v1;
                    px_has = 1;
                } else if (p_local_start >= 0 && p_local_start < real_samps_end &&
                           p_local_start < num_samps &&
                           trace_buf[p_local_start] != INT_MAX) {
                    double val = (double)trace_buf[p_local_start];
                    p_min = val;
                    p_max = val;
                    px_has = 1;
                }
            } else {
                if (p_local_start < 0)
                    p_local_start = 0;
                if (p_local_end > num_samps)
                    p_local_end = num_samps;

                long first_valid_k = -1, last_valid_k = -1;
                for (long local_k = p_local_start; local_k < p_local_end; local_k++) {
                    if (local_k >= real_samps_end)
                        break;
                    if (trace_buf[local_k] == INT_MAX)
                        continue;
                    double val = (double)trace_buf[local_k];
                    if (val < p_min) p_min = val;
                    if (val > p_max) p_max = val;
                    if (first_valid_k < 0) first_valid_k = local_k;
                    last_valid_k = local_k;
                    px_has = 1;
                }
                /* Conectar sin costuras con las columnas vecinas del mismo tramo. */
                if (px_has) {
                    if (first_valid_k == p_local_start && p_local_start > 0 &&
                        trace_buf[p_local_start - 1] != INT_MAX) {
                        double mid = 0.5 * ((double)trace_buf[p_local_start - 1] +
                                            (double)trace_buf[p_local_start]);
                        if (mid < p_min) p_min = mid;
                        if (mid > p_max) p_max = mid;
                    }
                    if (last_valid_k == p_local_end - 1 &&
                        p_local_end < real_samps_end &&
                        p_local_end < num_samps &&
                        trace_buf[p_local_end] != INT_MAX) {
                        double mid = 0.5 * ((double)trace_buf[p_local_end - 1] +
                                            (double)trace_buf[p_local_end]);
                        if (mid < p_min) p_min = mid;
                        if (mid > p_max) p_max = mid;
                    }
                }
            }

            if (px_has) {
                c->env_min[px] = p_min;
                c->env_max[px] = p_max;
                c->env_has[px] = 1;
                n_valid_cols++;
            } else {
                c->env_has[px] = 0;
            }
        }
    } else {
        for (int px = 0; px < width; px++)
            c->env_has[px] = 0;
    }

    /* Escala anti-glitch: si un punado de muestras corruptas (< 1.5 % de las
     * columnas) supera en > 10x al percentil 98.5, acotar env_max_abs para no
     * aplastar 6 minutos de sismo real a una linea plana de 2 px. */
    double max_abs = raw_max;
    if (found_first && has_data && n_valid_cols >= 64) {
        double *amps = (double *)malloc((size_t)n_valid_cols * sizeof(double));
        if (amps) {
            int m = 0;
            for (int px = 0; px < width; px++) {
                if (!c->env_has[px])
                    continue;
                double a = fabs(c->env_max[px]);
                double b = fabs(c->env_min[px]);
                amps[m++] = (a > b) ? a : b;
            }
            qsort(amps, (size_t)m, sizeof(double), cmp_double_asc);
            int idx985 = (int)((double)(m - 1) * 0.985);
            double p985 = amps[idx985];
            if (p985 >= 1.0 && max_abs > 10.0 * p985)
                max_abs = 2.5 * p985;
            free(amps);
        }
    }
    if (max_abs < 1.0 || !has_data || !found_first)
        max_abs = 1.0;
    c->env_max_abs = max_abs;

    c->env_valid = 1;
    return cache_hit ? 0 : 1;
}
