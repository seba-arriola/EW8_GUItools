#include "csnmags.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <assert.h>

/* test_pz.c - lector SAC PZ, evaluación, FFT y deconvolución. */

static void write_pz(const char *path, double constant, int nz, int np,
                     double zr, double zi, double pr, double pi)
{
    FILE *f = fopen(path, "w");
    fprintf(f, "CONSTANT %g\n", constant);
    fprintf(f, "ZEROS %d\n", nz);
    if (nz > 0) fprintf(f, "%g %g\n", zr, zi);
    fprintf(f, "POLES %d\n", np);
    if (np > 0) fprintf(f, "%g %g\n", pr, pi);
    fclose(f);
}

int main(void)
{
    const char *pf = "test/tmp_pz.pz";
    MagPZ pz, flat;

    /* 1) eval: H = 2 * s/(s+1) con s=j*2*pi*f */
    write_pz(pf, 2.0, 1, 1, 0.0, 0.0, -1.0, 0.0);
    assert(mag_pz_read(pf, &pz) == 0);
    assert(pz.nz == 1 && pz.np == 1);
    {
        double f = 1.0;
        MagCx h;
        double w = 2.0 * M_PI * f;
        double want = 2.0 * w / sqrt(w * w + 1.0);
        mag_pz_eval(&pz, f, &h);
        assert(fabs(sqrt(h.re * h.re + h.im * h.im) - want) < 1e-9);
    }
    remove(pf);

    /* 2) FFT round-trip */
    {
        long n = 8; double re[8] = {1, 2, 3, 4, 5, 6, 7, 8}, im[8] = {0};
        double re0[8]; long i;
        memcpy(re0, re, sizeof(re0));
        mag_fft(re, im, n, 0);
        mag_fft(re, im, n, 1);
        for (i = 0; i < n; i++) assert(fabs(re[i] - re0[i]) < 1e-9);
    }

    /* 3) Deconvolución con orig plana=2 y target plana=1 -> x/2 */
    {
        double x[256]; long i;
        MagPZ orig, tgt;
        for (i = 0; i < 256; i++) x[i] = 10.0 * sin(2.0 * M_PI * 3.0 * i / 64.0);
        mag_resp_make_disp(&orig, 2.0);
        mag_resp_make_disp(&tgt, 1.0);
        assert(mag_resp_convert(&orig, &tgt, x, 256, 0.01) == 0);
        /* intenta recuperar la sinusoide dividida por 2 en el centro */
        {
            double ref = 10.0 * sin(2.0 * M_PI * 3.0 * 128 / 64.0) / 2.0;
            assert(fabs(x[128] - ref) < 1.0);
        }
    }

    /* 4) target plana ganancia 1: identidad */
    {
        double x[256]; long i;
        for (i = 0; i < 256; i++) x[i] = 3.0 * cos(2.0 * M_PI * 2.0 * i / 64.0);
        mag_resp_make_disp(&flat, 1.0);
        assert(mag_resp_convert(&flat, &flat, x, 256, 0.01) == 0);
        assert(fabs(x[128] - 3.0 * cos(2.0 * M_PI * 2.0 * 128 / 64.0)) < 0.2);
    }

    /* 5) Deconvolución de banda ancha (2 polos, 3 ceros) con offset DC +25000 y rampa */
    {
        double x[2048];
        long i;
        double dt = 0.01, f = 1.0, amp_disp = 1000.0;
        MagPZ bb, disp;
        MagCx h1;
        memset(&bb, 0, sizeof(bb));
        bb.constant = 1.0;
        bb.nz = 3; /* 2 de velocidad + 1 de desplazamiento */
        bb.np = 2;
        bb.poles[0].re = -0.03701; bb.poles[0].im =  0.03701;
        bb.poles[1].re = -0.03701; bb.poles[1].im = -0.03701;
        mag_pz_eval(&bb, f, &h1);
        for (i = 0; i < 2048; i++) {
            double ang = 2.0 * M_PI * f * i * dt;
            /* señal filtrada por H(f) + offset DC grande + rampa */
            double sig = amp_disp * (h1.re * sin(ang) + h1.im * cos(ang));
            x[i] = 25000.0 + 2.5 * (double)i + sig;
        }
        mag_resp_make_disp(&disp, 1.0);
        {
            double f4[4] = { 0.05, 0.10, 20.0, 25.0 };
            assert(mag_resp_convert_ex(&bb, &disp, x, 2048, dt, f4, 0.05) == 0);
        }
        {
            double mx = 0.0;
            for (i = 512; i < 1536; i++) {
                if (fabs(x[i]) > mx) mx = fabs(x[i]);
            }
            assert(fabs(mx - amp_disp) / amp_disp < 0.02);
        }
    }

    /* 6) Pulso de fuente triangular P + pP invertido con offset DC +15000 -> Mwp */
    {
        double x[8192];
        long i, i0 = 2000, i1 = 6000;
        double dt = 0.02; /* 50 Hz, 163.84 s */
        double rho = 3400.0, alpha = 7900.0, fp = 1.0, r_km = 500.0;
        double want_m0 = 1.0e19; /* Mw = 6.60 */
        double area_m = want_m0 * fp / (4.0 * M_PI * rho * alpha * alpha * alpha * (r_km * 1000.0));
        double area_nm = area_m * 1.0e9;
        double dur = 6.0; /* triángulo de base 6 s -> altura = 2*area/dur */
        double h_pk = 2.0 * area_nm / dur;
        MagPZ flat_p;
        double f4[4] = { 0.003, 0.006, 20.0, 24.0 };
        double d_int, mw_got;

        for (i = 0; i < 8192; i++) {
            double t = (double)(i - i0) * dt;
            double u = 0.0;
            /* Pulso P positivo en [0, dur] */
            if (t >= 0.0 && t <= dur) {
                double half = 0.5 * dur;
                u += h_pk * (1.0 - fabs(t - half) / half);
            }
            /* Pulso pP invertido (70%) en [dur + 4, 2*dur + 4] */
            if (t >= dur + 4.0 && t <= 2.0 * dur + 4.0) {
                double half = 0.5 * dur;
                double tp = t - (dur + 4.0);
                u -= 0.7 * h_pk * (1.0 - fabs(tp - half) / half);
            }
            x[i] = 15000.0 + u;
        }
        mag_resp_make_disp(&flat_p, 1.0);
        assert(mag_resp_convert_ex(&flat_p, &flat_p, x, 8192, dt, f4, 0.05) == 0);
        /* Quitar línea base pre-P */
        {
            double base = 0.0;
            for (i = i0 - 250; i < i0 - 25; i++) base += x[i];
            base /= 225.0;
            for (i = i0; i < i1; i++) x[i] -= base;
        }
        d_int = mag_mwp_integrate(x, 8192, i0, i1, dt, 0);
        mw_got = mag_mwp(d_int, r_km, 4.5, rho, alpha, fp);
        assert(isfinite(mw_got) && fabs(mw_got - 6.60) < 0.12);
    }

    printf("test_pz OK\n");
    return 0;
}
