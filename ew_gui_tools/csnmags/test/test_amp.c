#include "csnmags.h"
#include <stdio.h>
#include <math.h>
#include <assert.h>

/* test_amp.c - medidas de amplitud/periodo y bandpass. */

int main(void)
{
    double x[1000];
    long i;
    for (i = 0; i < 1000; i++) x[i] = sin(2.0 * M_PI * 1.0 * i / 100.0);   /* 1 Hz, fs=100 */

    assert(fabs(mag_amp_zero2peak(x, 1000, 0, 1000) - 1.0) < 1e-6);
    {
        double p = mag_amp_period(x, 1000, 5, 995, 0.01);
        assert(fabs(p - 1.0) < 0.05);
    }
    {
        double a = mag_amp_peak2peak(x, 1000, 0, 1000, 0.01, 0.8);
        assert(fabs(a - 1.0) < 1e-6);
    }
    /* p2p sobre señal estrictamente positiva (verifica fix mn=mx=x[i0]) */
    {
        double pos[500];
        for (i = 0; i < 500; i++) pos[i] = 100.0 + 5.0 * sin(2.0 * M_PI * 2.0 * i / 100.0);
        assert(fabs(mag_amp_peak2peak(pos, 500, 0, 500, 0.01, 0.8) - 5.0) < 0.05);
        assert(fabs(mag_amp_peak2peak(pos, 500, 0, 20, 0.01, 0.8) - 2.5) < 0.2);
    }
    /* Periodo sub-muestra a fs = 20 Hz con T = 0.73 s (error < 1%) */
    {
        double y[200];
        double dt = 0.05, T = 0.73;
        for (i = 0; i < 200; i++) y[i] = sin(2.0 * M_PI * (i * dt) / T);
        {
            double p = mag_amp_period(y, 200, 10, 190, dt);
            assert(fabs(p - T) / T < 0.015);
        }
    }
    /* Detector de clipping y RMS en rango */
    {
        double clp[50];
        for (i = 0; i < 50; i++) clp[i] = 100.0 * sin(0.2 * i);
        assert(mag_trace_clipped(clp, 50, 0, 50, 8.0e6) == 0);
        clp[25] = 8.38e6;
        assert(mag_trace_clipped(clp, 50, 0, 50, 8.0e6) == 1);
        clp[25] = 0.0;
        clp[10] = clp[11] = clp[12] = clp[13] = 50000.0;
        assert(mag_trace_clipped(clp, 50, 0, 50, 8.0e6) == 1);
    }
    {
        double dc[1000];
        for (i = 0; i < 1000; i++) dc[i] = 5.0 + 0.5 * sin(2.0 * M_PI * 2.0 * i / 100.0);
        mag_bandpass(dc, 1000, 0.01, 0.5, 5.0, 4);
        /* tras un HP el DC decae: la media final debe ser pequeña */
        {
            double m = 0; long j;
            for (j = 500; j < 1000; j++) m += dc[j];
            m /= 500.0;
            assert(fabs(m) < 0.5);
        }
    }
    /* Ganancia unitaria exacta en banda angosta Ms_20 (0.045-0.056 Hz a T=20 s) */
    {
        static double ms20[8000]; /* 400 s a 20 Hz */
        double dt = 0.05, amp;
        for (i = 0; i < 8000; i++) ms20[i] = sin(2.0 * M_PI * 0.050 * (i * dt));
        mag_bandpass(ms20, 8000, dt, 0.045, 0.056, 4);
        amp = mag_amp_zero2peak(ms20, 8000, 5000, 7800);
        assert(fabs(amp - 1.0) < 0.02);
    }
    /* Ganancia unitaria en banda ancha Mb (0.5-2.0 Hz a T=1.0 s) */
    {
        double mb1[2000];
        double dt = 0.01, amp;
        for (i = 0; i < 2000; i++) mb1[i] = sin(2.0 * M_PI * 1.0 * (i * dt));
        mag_bandpass(mb1, 2000, dt, 0.5, 2.0, 4);
        amp = mag_amp_zero2peak(mb1, 2000, 800, 1900);
        assert(fabs(amp - 1.0) < 0.015);
    }
    printf("test_amp OK\n");
    return 0;
}
