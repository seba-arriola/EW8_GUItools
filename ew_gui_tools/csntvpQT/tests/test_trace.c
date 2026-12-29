/* Trazas: buffer circular por (estacion, canal), indice absoluto, huecos y las
 * guardas del port (estacion no listada, TRACE2 truncado, i2). */
#include <string.h>

#include "tvq_test.h"

int main(void)
{
    TvqConfig *cfg = tvq_t_cfg("one.sta", "AAA HHZ XX -- 1.0\n");
    char err[512];
    TvqCore *c;
    int32_t samples[100];
    char buf[8192];
    int len;
    int v = 0;
    TvqStationInfo si;

    for (int k = 0; k < 100; k++)
        samples[k] = 1000 + k;

    c = tvq_core_new(cfg, err, sizeof err);
    T_CHECK(c != NULL, "core nuevo");
    T_CHECK(c && tvq_core_load_stations(c, err, sizeof err) == 0,
            "carga 1 estacion");
    T_CHECK(tvq_core_nstations(c) == 1, "n_sta=1");

    /* --- paquete base: 100 muestras a 100 Hz desde t=1000 ---------------- */
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4", 100.0,
                      1000.0, 100, samples);
    T_CHECK(len > 0, "construye TRACE2 i4");
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "ingesta TRACE2");

    T_CHECK(tvq_core_station_info(c, 0, &si) == 1, "station_info");
    T_CHECK(si.rate > 99.9 && si.rate < 100.1, "rate 100 Hz");
    T_CHECK(si.cap == 120L * 60L * 100L, "buffer de 120 min por tasa");

    T_CHECK(tvq_core_sample(c, 0, 100000LL, &v) == 1 && v == 1000,
            "primera muestra");
    T_CHECK(tvq_core_sample(c, 0, 100099LL, &v) == 1 && v == 1099,
            "ultima muestra");

    /* --- hueco de 5 s: relleno INT_MAX, lo viejo intacto ----------------- */
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4", 100.0,
                      1005.0, 100, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "ingesta tras hueco");
    T_CHECK(tvq_core_sample(c, 0, 100150LL, &v) == 0,
            "hueco entre paquetes = sin dato");
    T_CHECK(tvq_core_sample(c, 0, 100050LL, &v) == 1 && v == 1050,
            "lo anterior al hueco no se pisa");
    T_CHECK(tvq_core_sample(c, 0, 100500LL, &v) == 1 && v == 1000,
            "el paquete nuevo entra en su indice absoluto");

    /* --- estacion no listada -------------------------------------------- */
    len = tvq_t_trace(buf, sizeof buf, "ZZZ", "HHZ", "XX", "--", "i4", 100.0,
                      1000.0, 10, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 0,
            "estacion no listada se ignora");
    T_CHECK(tvq_core_nstations(c) == 1, "no crea pistas fantasma");

    /* --- i2 -------------------------------------------------------------- */
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i2", 100.0,
                      1020.0, 10, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "i2 aceptado");
    T_CHECK(tvq_core_sample(c, 0, 102003LL, &v) == 1 && v == 1003,
            "i2 decodificado");

    /* --- fuera de orden: no retrocede el ultimo indice ------------------- */
    for (int k = 0; k < 100; k++)
        samples[k] = 7000 + k;
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4", 100.0,
                      1020.5, 100, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "paquete solapado aceptado");
    T_CHECK(tvq_core_sample(c, 0, 102055LL, &v) == 1 && v == 7005,
            "el solape escribe en su indice");
    T_CHECK(tvq_core_station_info(c, 0, &si) == 1 && si.t_last > 1020.9,
            "t_last no retrocede");

    /* --- TRACE2 truncado: nsamp grande, payload corto -------------------- */
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4", 100.0,
                      1030.0, 100, samples);
    ((TRACE2_HEADER *)buf)->nsamp = 5000;
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1,
            "TRACE2 con nsamp mentiroso no aborta");
    T_CHECK(tvq_core_sample(c, 0, 103099LL, &v) == 1,
            "escribe hasta la ultima muestra que trae");
    T_CHECK(tvq_core_sample(c, 0, 103500LL, &v) == 0,
            "no lee mas alla del payload");

    /* --- mensajes invalidos --------------------------------------------- */
    T_CHECK(tvq_core_ingest_trace(c, buf, 10) == 0, "mensaje corto ignorado");

    /* --- paquetes contiguos: NO pisa la ultima muestra con TVQ_GAP ------ */
    for (int k = 0; k < 100; k++)
        samples[k] = 2000 + k;
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4", 100.0,
                      1040.0, 100, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "contiguo parte 1");
    for (int k = 0; k < 100; k++)
        samples[k] = 3000 + k;
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4", 100.0,
                      1041.0, 100, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "contiguo parte 2");
    T_CHECK(tvq_core_sample(c, 0, 104099LL, &v) == 1 && v == 2099,
            "frontera contigua conserva la ultima muestra del paquete previo");
    T_CHECK(tvq_core_sample(c, 0, 104100LL, &v) == 1 && v == 3000,
            "frontera contigua escribe la primera muestra del siguiente");

    /* --- aislamiento SCNL: otro LOC o NET no contamina la pista --------- */
    for (int k = 0; k < 100; k++)
        samples[k] = -500000;
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "00", "i4", 100.0,
                      1040.0, 100, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 0,
            "otro location code (00 vs --) se ignora");
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "YY", "--", "i4", 100.0,
                      1040.0, 100, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 0,
            "otra red (YY vs XX) se ignora");
    T_CHECK(tvq_core_sample(c, 0, 104050LL, &v) == 1 && v == 2050,
            "muestras originales intactas ante otro LOC/NET");

    /* location nulo vacio "" equivale a "--" */
    for (int k = 0; k < 10; k++)
        samples[k] = 4400 + k;
    len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "", "i4", 100.0,
                      1050.0, 10, samples);
    T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1 &&
                tvq_core_sample(c, 0, 105005LL, &v) == 1 && v == 4405,
            "location vacio equivale a --");

    /* --- micro-jitter de samprate (Blockette 100) a epoch actual -------- */
    {
        const double ep = 1798553443.0;
        const long long base_idx = 179855344300LL;

        for (int k = 0; k < 100; k++)
            samples[k] = 500 + k;
        len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4",
                          100.00001, ep, 100, samples);
        T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "paquete B100 +jitter");
        for (int k = 0; k < 100; k++)
            samples[k] = 600 + k;
        len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4",
                          99.99999, ep + 1.0, 100, samples);
        T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "paquete B100 -jitter");
        T_CHECK(tvq_core_sample(c, 0, base_idx + 99LL, &v) == 1 && v == 599 &&
                    tvq_core_sample(c, 0, base_idx + 100LL, &v) == 1 && v == 600,
                "micro-jitter de samprate no desplaza indices a epoch 1.8e9");
    }

    /* --- big-endian s4 via WaveMsg2MakeLocal ---------------------------- */
    {
        TRACE2_HEADER *bh;
        uint32_t *bp;

        for (int k = 0; k < 10; k++)
            samples[k] = -12345 + k * 1000;
        len = tvq_t_trace(buf, sizeof buf, "AAA", "HHZ", "XX", "--", "i4",
                          100.0, 1060.0, 10, samples);
        bh = (TRACE2_HEADER *)buf;
        bh->version[0] = TRACE2_VERSION0;
        bh->version[1] = TRACE2_VERSION1;
        memcpy(bh->datatype, "s4", 3);
        /* invertir header y payload a big-endian */
        {
            uint32_t u32;
            uint64_t u64;
            memcpy(&u32, &bh->pinno, 4); u32 = __builtin_bswap32(u32); memcpy(&bh->pinno, &u32, 4);
            memcpy(&u32, &bh->nsamp, 4); u32 = __builtin_bswap32(u32); memcpy(&bh->nsamp, &u32, 4);
            memcpy(&u64, &bh->starttime, 8); u64 = __builtin_bswap64(u64); memcpy(&bh->starttime, &u64, 8);
            memcpy(&u64, &bh->endtime, 8); u64 = __builtin_bswap64(u64); memcpy(&bh->endtime, &u64, 8);
            memcpy(&u64, &bh->samprate, 8); u64 = __builtin_bswap64(u64); memcpy(&bh->samprate, &u64, 8);
        }
        bp = (uint32_t *)(buf + sizeof(TRACE2_HEADER));
        for (int k = 0; k < 10; k++)
            bp[k] = __builtin_bswap32(bp[k]);
        T_CHECK(tvq_core_ingest_trace(c, buf, len) == 1, "ingesta TRACE2 s4 big-endian");
        T_CHECK(tvq_core_sample(c, 0, 106000LL, &v) == 1 && v == -12345 &&
                    tvq_core_sample(c, 0, 106009LL, &v) == 1 && v == -3345,
                "s4 big-endian decodificado sin spikes");
    }

    tvq_core_free(c);
    tvq_config_free(cfg);

    printf(tvq_t_fail ? "FALLAS: test_trace\n" : "OK: test_trace\n");
    return tvq_t_fail ? 1 : 0;
}
