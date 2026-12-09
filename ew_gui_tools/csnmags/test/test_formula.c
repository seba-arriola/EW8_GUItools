#include "csnmags.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <assert.h>

/* test_formula.c - fórmulas puras y utilidades. */

static int approx(double a, double b, double tol) { return fabs(a - b) <= tol; }

int main(void)
{
    Tab1D q; int i;
    /* Tabla Q(Delta) = 0 para todo Delta (mb = log10(A/T) - 3) */
    q.n = 3; q.x[0] = 0; q.y[0] = 0; q.x[1] = 100; q.y[1] = 0; q.x[2] = 180; q.y[2] = 0;

    /* ML: A=1000 nm, dist=22.3 km -> log10(1000)+1.11*log10(22.3)+... */
    {
        double r = 22.3;
        double want = 3.0 + 1.11 * log10(r) + 0.00189 * r - 2.09;
        double got = mag_ml(1000.0, r, NULL, 1.11, 0.00189, -2.09);
        assert(approx(got, want, 1e-9));
        printf("ML ok: %.3f\n", got);
    }
    /* Mwp: con un M0 conocido */
    {
        double want_m0 = 1.0e19;
        double rho = 2700.0, alpha = 6000.0, fp = 0.6, r_km = 100.0;
        /* int_disp = M0*fp/(4*pi*rho*alpha^3*R) en m*s */
        double r_m = r_km * 1000.0;
        double disp_m = want_m0 * fp / (4.0 * M_PI * rho * alpha * alpha * alpha * r_m);
        double got = mag_mwp(disp_m * 1e9, r_km, 0.9, rho, alpha, fp);
        double want = (log10(want_m0) - 9.1) / 1.5;
        assert(approx(got, want, 1e-6));
        printf("Mwp ok: %.3f\n", got);
    }
    /* Mb: A=100 nm, T=1 s, Q=0 -> 2-3 = -1 */
    {
        double got = mag_mb(100.0, 1.0, 30.0, &q);
        assert(approx(got, log10(100.0) - 3.0, 1e-9));
        printf("Mb ok: %.3f\n", got);
    }
    /* Ms: A=1000 nm, T=20 s, Delta=60 -> log10(50)+1.66*log10(60)+0.3 */
    {
        double got = mag_ms(1000.0, 20.0, 60.0, 0, 1.66, 0.3);
        double want = log10(50.0) + 1.66 * log10(60.0) + 0.3;
        assert(approx(got, want, 1e-9));
        printf("Ms ok: %.3f\n", got);
    }
    /* Agregación: media limpia y mediana robusta a un outlier */
    {
        double v[5] = {4.5, 4.6, 4.4, 4.5, 4.5};
        double sig; int used;
        double m = mag_net(v, 5, 0, 2.0, &sig, &used);
        assert(used == 5);
        assert(m > 4.4 && m < 4.6);
        printf("net(mean) ok: %.3f (n=%d, sigma=%.3f)\n", m, used, sig);
    }
    {
        double v[5] = {4.5, 4.6, 4.4, 4.5, 9.0};
        double sig; int used;
        double m = mag_net(v, 5, 1, 2.0, &sig, &used);
        assert(used == 5);
        assert(m > 4.4 && m < 4.7);
        assert(sig < 0.25); /* MAD escalado es inmune al outlier 9.0 */
        printf("net(median) ok: %.3f (n=%d, MAD=%.3f)\n", m, used, sig);
    }
    /* Media truncada robusta con outlier extremo (inmune a masking) */
    {
        double v[5] = {4.2, 4.3, 4.1, 4.2, 9.8};
        double sig; int used;
        double m = mag_net(v, 5, 0, 2.0, &sig, &used);
        assert(used == 4);
        assert(approx(m, 4.2, 0.05));
        assert(sig < 0.15);
    }
    /* Ms_BB (variante 1: velocidad máxima en nm/s) */
    {
        double vmax = 2.0 * M_PI * (1000.0 / 20.0); /* equivalente a A=1000, T=20 */
        double ms20 = mag_ms(1000.0, 20.0, 60.0, 0, 1.66, 0.3);
        double msbb = mag_ms(vmax, 20.0, 60.0, 1, 1.66, 0.3);
        assert(approx(ms20, msbb, 1e-9));
    }
        /* Tabla 2D Q(Delta, h) */
    {
        const char *qf = "test/tmp_q2d.tab";
        FILE *f = fopen(qf, "w");
        Tab2D q2;
        fprintf(f, "# Q2D 10 100\n20 6.0 5.5\n40 6.6 6.1\n");
        fclose(f);
        assert(tab2d_load(qf, &q2) == 2);
        assert(approx(tab2d_interp(&q2, 30.0, 55.0), 6.05, 1e-6));
        remove(qf);
    }
    /* mag_mwp_integrate cuando |P2| > |P1| (P=+40 nm*s, pP+sP=-100 nm*s -> |P1-P2|=100) */
    {
        double u[1000];
        int k;
        double dt = 0.01, got_d;
        memset(u, 0, sizeof(u));
        /* [0..200): +20 nm durante 2 s -> area +40 nm*s (cum = +40) */
        for (k = 0; k < 200; k++) u[k] = 20.0;
        /* [400..600): -50 nm durante 2 s -> area -100 nm*s (cum = -60) */
        for (k = 400; k < 600; k++) u[k] = -50.0;
        got_d = mag_mwp_integrate(u, 1000, 0, 1000, dt, 0);
        assert(approx(got_d, 100.0, 1e-6));
    }
    /* Geometría y tiempo */
    {
        double d = mag_great_circle_deg(0, 0, 0, 1);
        assert(approx(d, 1.0, 1e-6));
        assert(approx(mag_epi_km(1.0), 111.1949, 1e-3));
        assert(approx(mag_ymdhms_epoch(1970, 1, 1, 0, 0, 0.0), 0.0, 1e-6));
        assert(approx(mag_ymdhms_epoch(2020, 1, 1, 0, 0, 0.0), 1577836800.0, 1e-3));
        assert(approx(mag_ymdhms_epoch(2024, 5, 1, 12, 30, 45.678),
                      1714566645.678, 1e-6));
        /* ML negativa válida (sismo pequeño cercano) */
        {
            double ml_neg = mag_ml(2.0, 10.0, NULL, 1.11, 0.00189, -2.09);
            assert(isfinite(ml_neg) && ml_neg < 0.0 && ml_neg > -1.0);
        }
        /* Entradas inválidas devuelven NAN */
        assert(isnan(mag_ml(0.0, 10.0, NULL, 1.11, 0.00189, -2.09)));
        assert(isnan(mag_mb(100.0, 1.0, 30.0, NULL)));
        /* Retardo S-P IASP91 embebido */
        {
            double sp3 = mag_sp_delay_s(3.0, 10.0);
            double sp30 = mag_sp_delay_s(30.0, 10.0);
            double sp120 = mag_sp_delay_s(10.0, 120.0);
            assert(sp3 > 30.0 && sp3 < 42.0);
            assert(sp30 > 270.0 && sp30 < 310.0);
            assert(sp120 > 90.0 && sp120 < 115.0);
        }
    }
    (void)i;
    printf("test_formula OK\n");
    return 0;
}
