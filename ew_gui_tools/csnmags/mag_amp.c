#include "csnmags.h"

#include <math.h>

/*
 * mag_amp.c - Medidas de amplitud y periodo sobre series temporales double.
 * Filtro bandpass RBJ (Butterworth Q=1/sqrt(2)) implementado en dobles para no
 * depender de la capa dsp (que trabaja en int32).
 */

double mag_amp_zero2peak(const double *x, long n, long i0, long i1)
{
    double a = 0.0;
    long   i;
    if (!x) return 0.0;
    if (i0 < 0) i0 = 0;
    if (i1 > n) i1 = n;
    for (i = i0; i < i1; i++) {
        double v = fabs(x[i]);
        if (v > a) a = v;
    }
    return a;
}

double mag_amp_peak2peak(const double *x, long n, long i0, long i1, double dt,
                         double window_s)
{
    long w, i, len;
    double best = 0.0;
    long *min_q = NULL, *max_q = NULL;
    long min_h = 0, min_t = 0, max_h = 0, max_t = 0;

    if (!x || dt <= 0.0) return 0.0;
    if (i0 < 0) i0 = 0;
    if (i1 > n) i1 = n;
    len = i1 - i0;
    if (len < 2) return 0.0;

    w = (long)(window_s / dt + 0.5);
    if (w < 2) w = 2;
    if (len <= w) {
        double mn = x[i0], mx = x[i0];
        for (i = i0 + 1; i < i1; i++) {
            if (x[i] < mn) mn = x[i];
            if (x[i] > mx) mx = x[i];
        }
        return 0.5 * (mx - mn);
    }

    min_q = (long *)malloc((size_t)len * sizeof(long));
    max_q = (long *)malloc((size_t)len * sizeof(long));
    if (!min_q || !max_q) {
        free(min_q); free(max_q);
        for (i = i0 + w - 1; i < i1; i++) {
            long j;
            double mn = x[i - w + 1], mx = x[i - w + 1];
            for (j = i - w + 2; j <= i; j++) {
                if (x[j] < mn) mn = x[j];
                if (x[j] > mx) mx = x[j];
            }
            if (0.5 * (mx - mn) > best) best = 0.5 * (mx - mn);
        }
        return best;
    }

    /* Barrido O(N) con dos colas monótonas de índices. */
    for (i = i0; i < i1; i++) {
        double v = x[i];
        while (min_t > min_h && x[min_q[min_t - 1]] >= v) min_t--;
        min_q[min_t++] = i;
        while (max_t > max_h && x[max_q[max_t - 1]] <= v) max_t--;
        max_q[max_t++] = i;

        if (min_q[min_h] <= i - w) min_h++;
        if (max_q[max_h] <= i - w) max_h++;

        if (i >= i0 + w - 1) {
            double hpp = 0.5 * (x[max_q[max_h]] - x[min_q[min_h]]);
            if (hpp > best) best = hpp;
        }
    }
    free(min_q);
    free(max_q);
    return best;
}

double mag_amp_period(const double *x, long n, long i0, long i1, double dt)
{
    long i, ipk = -1;
    int  got_before = 0, got_after = 0;
    double amax = 0.0, mean = 0.0, zc_before = 0.0, zc_after = 0.0;
    if (!x || dt <= 0.0) return 0.0;
    if (i0 < 0) i0 = 0;
    if (i1 > n) i1 = n;
    if (i1 - i0 < 3) return 0.0;

    for (i = i0; i < i1; i++) mean += x[i];
    mean /= (double)(i1 - i0);

    for (i = i0; i < i1; i++) {
        double v = fabs(x[i] - mean);
        if (v > amax) { amax = v; ipk = i; }
    }
    if (ipk < 0 || amax <= 0.0) return 0.0;

    /* Cruce por cero anterior con interpolación lineal sub-muestra */
    for (i = ipk; i > i0; i--) {
        double y1 = x[i - 1] - mean, y2 = x[i] - mean;
        if (y1 * y2 <= 0.0) {
            double den = fabs(y1) + fabs(y2);
            zc_before = (den > 0.0) ? ((double)(i - 1) + fabs(y1) / den) : (double)i;
            got_before = 1;
            break;
        }
    }
    /* Cruce por cero posterior con interpolación lineal sub-muestra */
    for (i = ipk; i < i1 - 1; i++) {
        double y1 = x[i] - mean, y2 = x[i + 1] - mean;
        if (y1 * y2 <= 0.0) {
            double den = fabs(y1) + fabs(y2);
            zc_after = (den > 0.0) ? ((double)i + fabs(y1) / den) : (double)i;
            got_after = 1;
            break;
        }
    }
    if (!got_before || !got_after || zc_after <= zc_before) return 0.0;
    return 2.0 * (zc_after - zc_before) * dt;
}

double mag_rms(const double *x, long n)
{
    double s = 0.0;
    long i;
    if (!x || n <= 0) return 0.0;
    for (i = 0; i < n; i++) s += x[i] * x[i];
    return sqrt(s / (double)n);
}

double mag_rms_range(const double *x, long n, long i0, long i1)
{
    double mean = 0.0, s = 0.0;
    long i, cnt;
    if (!x || n <= 0) return 0.0;
    if (i0 < 0) i0 = 0;
    if (i1 > n) i1 = n;
    cnt = i1 - i0;
    if (cnt <= 0) return 0.0;
    for (i = i0; i < i1; i++) mean += x[i];
    mean /= (double)cnt;
    for (i = i0; i < i1; i++) {
        double d = x[i] - mean;
        s += d * d;
    }
    return sqrt(s / (double)cnt);
}

int mag_trace_clipped(const double *raw, long n, long i0, long i1,
                      double clip_thresh)
{
    long i, flat = 1;
    if (!raw || n <= 0) return 0;
    if (i0 < 0) i0 = 0;
    if (i1 > n) i1 = n;
    if (i1 <= i0) return 0;
    for (i = i0; i < i1; i++) {
        double av = fabs(raw[i]);
        if (clip_thresh > 0.0 && av >= clip_thresh) return 1;
        if (i > i0 && raw[i] == raw[i - 1] && av >= 1.0e4) {
            flat++;
            if (flat >= 4) return 1;
        } else {
            flat = 1;
        }
    }
    return 0;
}

/* --------------------------- biquad --------------------------- */

typedef struct { double b0, b1, b2, a1, a2; } Biquad;

static Biquad make_lp(double fc, double fs)
{
    Biquad q; double w0 = 2.0 * M_PI * fc / fs, c = cos(w0), s = sin(w0);
    double alpha = s / (2.0 * 0.7071067811865476), a0 = 1.0 + alpha;
    q.b0 = ((1.0 - c) / 2.0) / a0;
    q.b1 = (1.0 - c) / a0;
    q.b2 = ((1.0 - c) / 2.0) / a0;
    q.a1 = (-2.0 * c) / a0;
    q.a2 = (1.0 - alpha) / a0;
    return q;
}

static Biquad make_hp(double fc, double fs)
{
    Biquad q; double w0 = 2.0 * M_PI * fc / fs, c = cos(w0), s = sin(w0);
    double alpha = s / (2.0 * 0.7071067811865476), a0 = 1.0 + alpha;
    q.b0 = ((1.0 + c) / 2.0) / a0;
    q.b1 = (-(1.0 + c)) / a0;
    q.b2 = ((1.0 + c) / 2.0) / a0;
    q.a1 = (-2.0 * c) / a0;
    q.a2 = (1.0 - alpha) / a0;
    return q;
}

static void apply_biquad(const Biquad *q, double *x, long n)
{
    double z1 = 0.0, z2 = 0.0;
    long i;
    for (i = 0; i < n; i++) {
        double in = x[i];
        double out = q->b0 * in + z1;
        z1 = q->b1 * in - q->a1 * out + z2;
        z2 = q->b2 * in - q->a2 * out;
        x[i] = out;
    }
}

void mag_bandpass(double *x, long n, double dt, double f_lo, double f_hi, int order)
{
    double fs = 1.0 / dt;
    int    reps = (order >= 4) ? 2 : 1;
    int    i;
    if (!x || n <= 0 || dt <= 0.0) return;
    if (f_lo > 0.0 && f_lo < fs / 2.0) {
        Biquad hp = make_hp(f_lo, fs);
        for (i = 0; i < reps; i++) apply_biquad(&hp, x, n);
    }
    if (f_hi > 0.0 && f_hi < fs / 2.0) {
        Biquad lp = make_lp(f_hi, fs);
        for (i = 0; i < reps; i++) apply_biquad(&lp, x, n);
    }
}

/* Duración aparente de ruptura T0 (Lomax & Michelini 2009) medida sobre la
 * envolvente suavizada de alta frecuencia (1-5 Hz) de la onda P en [i0, i1). */
double mag_mwpd_duration(const double *raw, long n, long i0, long i1, double dt)
{
    long len, i, win, ipk = 0, iend = 0;
    double *hf, *env, emax = 0.0, thresh;

    if (!raw || dt <= 0.0) return 0.0;
    if (i0 < 0) i0 = 0;
    if (i1 > n) i1 = n;
    len = i1 - i0;
    if (len < 10) return 0.0;

    hf  = (double *)malloc((size_t)len * sizeof(double));
    env = (double *)calloc((size_t)len, sizeof(double));
    if (!hf || !env) { free(hf); free(env); return 0.0; }

    for (i = 0; i < len; i++) hf[i] = raw[i0 + i];
    /* Quitar media local y filtrar 1-5 Hz */
    {
        double m = 0.0;
        for (i = 0; i < len; i++) m += hf[i];
        m /= (double)len;
        for (i = 0; i < len; i++) hf[i] -= m;
    }
    mag_bandpass(hf, len, dt, 1.0, 5.0, 4);

    /* Envolvente cuadrática suavizada en ventana de 2.0 s */
    win = (long)(2.0 / dt + 0.5);
    if (win < 1) win = 1;
    {
        double acc = 0.0;
        for (i = 0; i < len; i++) {
            acc += hf[i] * hf[i];
            if (i >= win) acc -= hf[i - win] * hf[i - win];
            env[i] = acc / (double)((i + 1 < win) ? (i + 1) : win);
            if (env[i] > emax) { emax = env[i]; ipk = i; }
        }
    }
    free(hf);
    if (emax <= 0.0) { free(env); return 0.0; }

    thresh = 0.15 * emax;
    iend = ipk;
    for (i = len - 1; i >= ipk; i--) {
        if (env[i] >= thresh) { iend = i; break; }
    }
    free(env);
    return (double)(iend + 1) * dt;
}
