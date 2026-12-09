#include "csnmags.h"

#include <math.h>
#include <string.h>

/*
 * mag_formula.c - Fórmulas puras (sin EarthWorm) y utilidades geométricas.
 * Todas testeables headless.
 *
 * Unidades:
 *   amp_nm        amplitud de desplazamiento en nanómetros
 *   period_s      periodo en segundos
 *   dist_km       distancia (hipo o epi según Ml_DistType)
 *   delta_deg     distancia epicentral en grados
 *   int_disp_nm_s integral de desplazamiento vertical en nm*s
 */

/* ------------------------------ Tablas 1D ------------------------------ */

int tab1d_load(const char *path, Tab1D *t)
{
    FILE *f;
    char  line[256];
    t->n = 0;
    f = fopen(path, "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        double x, y;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%lf %lf", &x, &y) != 2) continue;
        if (t->n >= 256) break;
        t->x[t->n] = x; t->y[t->n] = y; t->n++;
    }
    fclose(f);
    return t->n;
}

double tab1d_interp(const Tab1D *t, double x)
{
    int i;
    if (!t || t->n == 0) return 0.0;
    if (t->n == 1 || x <= t->x[0]) return t->y[0];
    if (x >= t->x[t->n - 1]) return t->y[t->n - 1];
    for (i = 1; i < t->n; i++) {
        if (x <= t->x[i]) {
            double dx = t->x[i] - t->x[i - 1];
            if (dx <= 0.0) return t->y[i];
            return t->y[i - 1] + (t->y[i] - t->y[i - 1]) * (x - t->x[i - 1]) / dx;
        }
    }
    return t->y[t->n - 1];
}

/* Carga tabla 2D Q(Delta, h) si la primera línea empieza por "# Q2D" seguida
 * de las profundidades en km, y cada fila posterior es: delta q(h0) q(h1)... */
int tab2d_load(const char *path, Tab2D *t)
{
    FILE *f;
    char  line[512];
    int   got_hdr = 0;

    memset(t, 0, sizeof(*t));
    if (!path || !path[0]) return -1;
    f = fopen(path, "r");
    if (!f) return -1;

    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\n' || *p == '\0') continue;
        if (!got_hdr) {
            if (strncmp(p, "# Q2D", 5) != 0) { fclose(f); return -1; }
            p += 5;
            while (*p && t->nh < 16) {
                char *end = NULL;
                double hv = strtod(p, &end);
                if (end == p) break;
                t->h[t->nh++] = hv;
                p = end;
            }
            if (t->nh < 1) { fclose(f); return -1; }
            got_hdr = 1;
            continue;
        }
        if (*p == '#') continue;
        if (t->nd >= 128) break;
        {
            char *end = NULL;
            double dv = strtod(p, &end);
            int ih;
            if (end == p) continue;
            p = end;
            t->d[t->nd] = dv;
            for (ih = 0; ih < t->nh; ih++) {
                double qv = strtod(p, &end);
                if (end == p) break;
                t->v[ih][t->nd] = qv;
                p = end;
            }
            if (ih == t->nh) t->nd++;
        }
    }
    fclose(f);
    return (t->nd > 0 && t->nh > 0) ? t->nd : -1;
}

double tab2d_interp(const Tab2D *t, double d, double h)
{
    int id = 0, ih = 0;
    double fd = 0.0, fh = 0.0, v00, v01, v10, v11, v0, v1;
    if (!t || t->nd <= 0 || t->nh <= 0) return NAN;

    if (t->nd == 1 || d <= t->d[0]) { id = 0; fd = 0.0; }
    else if (d >= t->d[t->nd - 1])  { id = t->nd - 2; fd = 1.0; }
    else {
        for (id = 0; id < t->nd - 1; id++) {
            if (d <= t->d[id + 1]) {
                double dx = t->d[id + 1] - t->d[id];
                fd = (dx > 0.0) ? ((d - t->d[id]) / dx) : 0.0;
                break;
            }
        }
    }
    if (t->nh == 1 || h <= t->h[0]) { ih = 0; fh = 0.0; }
    else if (h >= t->h[t->nh - 1])  { ih = t->nh - 2; fh = 1.0; }
    else {
        for (ih = 0; ih < t->nh - 1; ih++) {
            if (h <= t->h[ih + 1]) {
                double dh = t->h[ih + 1] - t->h[ih];
                fh = (dh > 0.0) ? ((h - t->h[ih]) / dh) : 0.0;
                break;
            }
        }
    }
    if (t->nd == 1) {
        if (t->nh == 1) return t->v[0][0];
        return t->v[ih][0] + fh * (t->v[ih + 1][0] - t->v[ih][0]);
    }
    if (t->nh == 1)
        return t->v[0][id] + fd * (t->v[0][id + 1] - t->v[0][id]);

    v00 = t->v[ih][id];     v01 = t->v[ih][id + 1];
    v10 = t->v[ih + 1][id]; v11 = t->v[ih + 1][id + 1];
    v0 = v00 + fd * (v01 - v00);
    v1 = v10 + fd * (v11 - v10);
    return v0 + fh * (v1 - v0);
}

/* ------------------------------ ML ------------------------------ */

double mag_ml(double amp_nm, double dist_km, const Tab1D *loga0,
              double c1, double c2, double c3)
{
    double corr;
    if (amp_nm <= 0.0 || !isfinite(amp_nm)) return NAN;
    if (dist_km <= 0.0) dist_km = 1.0;
    if (loga0 && loga0->n > 0) corr = tab1d_interp(loga0, dist_km);
    else                       corr = c1 * log10(dist_km) + c2 * dist_km + c3;
    return log10(amp_nm) + corr;
}

/* ------------------------------ Mwp ------------------------------ */

double mag_mwp(double int_disp_nm_s, double dist_km, double delta_deg,
               double rho, double alpha, double fp)
{
    double r_m, disp_m, m0;
    (void)delta_deg;
    if (int_disp_nm_s <= 0.0 || !isfinite(int_disp_nm_s) ||
        dist_km <= 0.0 || rho <= 0.0 || alpha <= 0.0 || fp <= 0.0) return NAN;
    r_m    = dist_km * 1000.0;
    disp_m = fabs(int_disp_nm_s) * 1.0e-9;         /* nm*s -> m*s */
    m0     = 4.0 * M_PI * rho * alpha * alpha * alpha * r_m * disp_m / fp;
    if (m0 <= 0.0 || !isfinite(m0)) return NAN;
    return (log10(m0) - 9.1) / 1.5;
}

/* Integración bipolar de Tsuboi et al. (1995, 1999) / Whitmore et al. (2002)
 * sobre desplazamiento vertical u_nm[i0..i1) ya centrado en cero pre-P.
 * Calcula D = max(|I(t)|, max_{|t2-t1| <= 30 s} |I(t2) - I(t1)|) en nm*s,
 * capturando tanto pulsos unipolares como interferencia P + pP/sP incluso
 * cuando el segundo extremo supera en valor absoluto al primero (|P2| > |P1|),
 * sin acumular deriva lejana a >30 s. */
double mag_mwp_integrate(const double *u_nm, long n, long i0, long i1,
                         double dt, int peak_mode)
{
    long len, i, w_pp;
    double *cum = NULL;
    long *min_q = NULL, *max_q = NULL;
    long min_h = 0, min_t = 0, max_h = 0, max_t = 0;
    double acc = 0.0, max_abs = 0.0, max_p2p = 0.0;
    (void)peak_mode;

    if (!u_nm || dt <= 0.0) return 0.0;
    if (i0 < 0) i0 = 0;
    if (i1 > n) i1 = n;
    len = i1 - i0;
    if (len < 5) return 0.0;

    /* incluimos cum[0] = 0.0 (nivel pre-P en t = i0) + len puntos integrados */
    cum   = (double *)malloc((size_t)(len + 1) * sizeof(double));
    min_q = (long *)malloc((size_t)(len + 1) * sizeof(long));
    max_q = (long *)malloc((size_t)(len + 1) * sizeof(long));
    if (!cum || !min_q || !max_q) {
        free(cum); free(min_q); free(max_q);
        for (i = i0; i < i1; i++) {
            acc += u_nm[i] * dt;
            if (fabs(acc) > max_abs) max_abs = fabs(acc);
        }
        return max_abs;
    }

    cum[0] = 0.0;
    for (i = 0; i < len; i++) {
        acc += u_nm[i0 + i] * dt;
        cum[i + 1] = acc;
        if (fabs(acc) > max_abs) max_abs = fabs(acc);
    }

    /* Ventana máxima pP-P (~30 s cubre reflexiones pP/sP corticales e interplaca) */
    w_pp = (long)(30.0 / dt + 0.5);
    if (w_pp < 5) w_pp = 5;
    if (w_pp > len + 1) w_pp = len + 1;

    for (i = 0; i <= len; i++) {
        double v = cum[i];
        while (min_t > min_h && cum[min_q[min_t - 1]] >= v) min_t--;
        min_q[min_t++] = i;
        while (max_t > max_h && cum[max_q[max_t - 1]] <= v) max_t--;
        max_q[max_t++] = i;

        if (min_q[min_h] <= i - w_pp) min_h++;
        if (max_q[max_h] <= i - w_pp) max_h++;

        {
            double p2p = cum[max_q[max_h]] - cum[min_q[min_h]];
            if (p2p > max_p2p) max_p2p = p2p;
        }
    }

    free(cum);
    free(min_q);
    free(max_q);
    return (max_p2p > max_abs) ? max_p2p : max_abs;
}

/* Tabla embebida ligera IASP91 de retardo (t_S - t_P) en segundos por
 * (delta_deg, depth_km) para acotar ventanas P antes de la llegada S. */
double mag_sp_delay_s(double delta_deg, double depth_km)
{
    static const double D_GRID[14] = {
        0.5, 1.0, 2.0, 3.0, 5.0, 8.0, 10.0, 15.0, 20.0, 30.0, 40.0, 60.0, 80.0, 100.0
    };
    static const double H_GRID[5] = { 10.0, 50.0, 120.0, 250.0, 600.0 };
    static const double SP_TAB[5][14] = {
        /* h=10 km */
        {  7.2, 13.5, 25.0, 36.2, 57.8, 88.5, 108.0, 154.0, 198.0, 294.0, 366.0, 495.0, 598.0, 665.0 },
        /* h=50 km */
        {  8.6, 13.8, 24.5, 35.4, 56.5, 86.8, 106.0, 151.5, 195.0, 290.0, 362.0, 490.0, 592.0, 658.0 },
        /* h=120 km */
        { 13.2, 16.5, 25.2, 34.8, 54.5, 83.5, 102.0, 146.5, 189.0, 283.0, 354.0, 480.0, 580.0, 645.0 },
        /* h=250 km */
        { 22.8, 24.5, 30.0, 37.5, 54.0, 80.0,  97.5, 139.0, 180.0, 271.0, 340.0, 462.0, 560.0, 622.0 },
        /* h=600 km */
        { 46.5, 47.2, 49.5, 53.0, 63.0, 81.0,  94.5, 128.0, 164.0, 244.0, 308.0, 422.0, 512.0, 570.0 }
    };
    int id = 0, ih = 0;
    double fd = 0.0, fh = 0.0, v00, v01, v10, v11, v0, v1;

    if (delta_deg <= D_GRID[0]) {
        /* Escalado local proporcional a distancia hipocentral */
        double epi = delta_deg * 111.1949;
        double hypo = sqrt(epi * epi + depth_km * depth_km);
        return hypo / 8.0;
    }
    if (delta_deg >= D_GRID[13]) { id = 12; fd = 1.0; }
    else {
        for (id = 0; id < 13; id++) {
            if (delta_deg <= D_GRID[id + 1]) {
                fd = (delta_deg - D_GRID[id]) / (D_GRID[id + 1] - D_GRID[id]);
                break;
            }
        }
    }
    if (depth_km <= H_GRID[0]) { ih = 0; fh = 0.0; }
    else if (depth_km >= H_GRID[4]) { ih = 3; fh = 1.0; }
    else {
        for (ih = 0; ih < 4; ih++) {
            if (depth_km <= H_GRID[ih + 1]) {
                fh = (depth_km - H_GRID[ih]) / (H_GRID[ih + 1] - H_GRID[ih]);
                break;
            }
        }
    }
    v00 = SP_TAB[ih][id];     v01 = SP_TAB[ih][id + 1];
    v10 = SP_TAB[ih + 1][id]; v11 = SP_TAB[ih + 1][id + 1];
    v0 = v00 + fd * (v01 - v00);
    v1 = v10 + fd * (v11 - v10);
    return v0 + fh * (v1 - v0);
}

/* ------------------------------ Mb ------------------------------ */

double mag_mb_q(double amp_nm, double period_s, double q_val)
{
    if (amp_nm <= 0.0 || !isfinite(amp_nm) || period_s <= 0.0 ||
        !isfinite(period_s) || !isfinite(q_val))
        return NAN;
    return log10(amp_nm / period_s) + q_val - 3.0;
}

double mag_mb(double amp_nm, double period_s, double delta_deg, const Tab1D *qtab)
{
    double q;
    if (amp_nm <= 0.0 || !isfinite(amp_nm) || period_s <= 0.0 || !isfinite(period_s))
        return NAN;
    if (qtab && qtab->n > 0) q = tab1d_interp(qtab, delta_deg);
    else                     return NAN;   /* sin tabla Q no se calcula */
    return mag_mb_q(amp_nm, period_s, q);
}

/* ------------------------------ Ms ------------------------------ */

double mag_ms(double amp_nm, double period_s, double delta_deg, int variant,
              double k1, double k2)
{
    if (amp_nm <= 0.0 || !isfinite(amp_nm) || delta_deg <= 0.0) return NAN;
    if (variant == 1) {
        /* Ms_BB (IASPEI 2013): amp_nm es Vmax en nm/s en banda 3-60 s */
        return log10(amp_nm / (2.0 * M_PI)) + k1 * log10(delta_deg) + k2;
    }
    if (period_s <= 0.0 || !isfinite(period_s)) return NAN;
    return log10(amp_nm / period_s) + k1 * log10(delta_deg) + k2;
}

/* ------------------------------ Agregación de red ------------------------------ */

static double median_of(double *a, int n)
{
    /* ordena una copia pequeña (n <= MAG_MAX_STA) */
    double tmp[MAG_MAX_STA];
    int i, j;
    if (n <= 0) return 0.0;
    if (n > MAG_MAX_STA) n = MAG_MAX_STA;
    memcpy(tmp, a, (size_t)n * sizeof(double));
    for (i = 1; i < n; i++) {
        double v = tmp[i];
        for (j = i - 1; j >= 0 && tmp[j] > v; j--) tmp[j + 1] = tmp[j];
        tmp[j + 1] = v;
    }
    return (n % 2) ? tmp[n / 2] : 0.5 * (tmp[n / 2 - 1] + tmp[n / 2]);
}

static double mad_of(const double *a, int n, double med)
{
    double dev[MAG_MAX_STA];
    int i;
    if (n <= 1) return 0.0;
    if (n > MAG_MAX_STA) n = MAG_MAX_STA;
    for (i = 0; i < n; i++) dev[i] = fabs(a[i] - med);
    return 1.4826 * median_of(dev, n);
}

double mag_net(const double *per_sta, int n, int use_median, double trunc_k,
               double *sigma_out, int *n_used_out)
{
    double med, s_rob, sum = 0.0, mean, var = 0.0;
    int    i, used = 0;

    if (sigma_out)  *sigma_out = 0.0;
    if (n_used_out) *n_used_out = 0;
    if (n <= 0) return 0.0;
    if (n > MAG_MAX_STA) n = MAG_MAX_STA;

    med = median_of((double *)per_sta, n);

    if (use_median) {
        if (sigma_out)  *sigma_out = (n > 1) ? mad_of(per_sta, n, med) : 0.0;
        if (n_used_out) *n_used_out = n;
        return med;
    }

    if (n >= 3 && trunc_k > 0.0) {
        /* Rechazo de outliers inmune al masking mediante mediana + MAD */
        s_rob = mad_of(per_sta, n, med);
        if (s_rob < 0.15) s_rob = 0.15;
        for (i = 0; i < n; i++) {
            if (fabs(per_sta[i] - med) <= trunc_k * s_rob) {
                sum += per_sta[i];
                used++;
            }
        }
        if (used >= 2) {
            mean = sum / (double)used;
            for (i = 0; i < n; i++) {
                if (fabs(per_sta[i] - med) <= trunc_k * s_rob) {
                    double d = per_sta[i] - mean;
                    var += d * d;
                }
            }
            if (sigma_out)  *sigma_out = sqrt(var / (double)(used - 1));
            if (n_used_out) *n_used_out = used;
            return mean;
        }
    }

    sum = 0.0;
    for (i = 0; i < n; i++) sum += per_sta[i];
    mean = sum / (double)n;
    if (n > 1) {
        for (i = 0; i < n; i++) {
            double d = per_sta[i] - mean;
            var += d * d;
        }
        if (sigma_out) *sigma_out = sqrt(var / (double)(n - 1));
    }
    if (n_used_out) *n_used_out = n;
    return mean;
}

/* ------------------------------ Geometría ------------------------------ */

double mag_great_circle_deg(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * M_PI / 180.0, p2 = lat2 * M_PI / 180.0;
    double dl = (lon2 - lon1) * M_PI / 180.0;
    double c = sin(p1) * sin(p2) + cos(p1) * cos(p2) * cos(dl);
    if (c > 1.0) c = 1.0;
    if (c < -1.0) c = -1.0;
    return acos(c) * 180.0 / M_PI;
}

double mag_epi_km(double delta_deg) { return delta_deg * 111.1949; }

double mag_hypo_km(double epi_km, double depth_km)
{
    return sqrt(epi_km * epi_km + depth_km * depth_km);
}

/* ------------------------------ Tiempo ------------------------------ */

double mag_ymdhms_epoch(int y, int m, int d, int hh, int mi, double ss)
{
    long long yy = y;
    unsigned long long era, yoe, doy, doe;
    long long days, base_secs;
    if (m <= 2) yy -= 1;
    era = (yy >= 0 ? (unsigned long long)yy : (unsigned long long)(yy - 399)) / 400;
    yoe = (unsigned long long)(yy - (long long)(era * 400));
    doy = (153ULL * (unsigned long long)(m + (m > 2 ? -3 : 9)) + 2ULL) / 5ULL
          + (unsigned long long)(d - 1);
    doe = yoe * 365ULL + yoe / 4ULL - yoe / 100ULL + doy;
    days = (long long)(era * 146097ULL + doe) - 719468LL;
    base_secs = days * 86400LL + (long long)hh * 3600LL + (long long)mi * 60LL;
    return (double)base_secs + ss;
}

const char *mag_magtype_name(int imagtype)
{
    switch (imagtype) {
        case 1:  return "ML";
        case 3:  return "Mb";
        case 4:  return "Ms";
        case 5:  return "Mwp";
        default: return "?";
    }
}
