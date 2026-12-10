#define _GNU_SOURCE
#include "wstore_writer.h"
#include "wstore_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char          sta[8], net[10], loc[4], chan[8];
    WStoreWriter *w;
} CEntry;

int main(int argc, char **argv)
{
    const char   *traces = NULL, *root = NULL;
    FILE         *f;
    CEntry       *ents = NULL;
    int           ne = 0, cap = 0;
    TRACE2_HEADER h;
    uint8_t      *raw = NULL;
    size_t        rawcap = 0;
    long          nrec = 0, nskip = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!traces) traces = argv[i];
    }
    if (!traces || !root) {
        fprintf(stderr, "Uso: wstore_import <traces> --root <store>\n");
        return 1;
    }

    f = fopen(traces, "rb");
    if (!f) { perror(traces); return 1; }

    while (fread(&h, sizeof(h), 1, f) == 1) {
        int      is_int = 0, need_swap = 0, esz;
        size_t   nbytes;
        int32_t *conv = NULL;
        CEntry  *e = NULL;
        char     s_sta[8], s_net[10], s_loc[4], s_chan[8];

        esz = wstore_datatype_info(h.datatype, &is_int, &need_swap);
        if (esz == 0) break;   /* datatype desconocido: no sabemos avanzar el stream */
        if (need_swap) wstore_swap_header(&h);
        if (h.nsamp <= 0 || h.nsamp > WSTORE_MAX_NSAMP) break;

        nbytes = (size_t)h.nsamp * (size_t)esz;
        if (nbytes > rawcap) {
            uint8_t *nr = (uint8_t *)realloc(raw, nbytes);
            if (!nr) { free(raw); free(ents); fclose(f); return 1; }
            raw = nr;
            rawcap = nbytes;
        }
        if (fread(raw, 1, nbytes, f) != nbytes) break;

        if (!is_int || !wstore_header_valid(&h)) { nskip++; continue; }
        if (wstore_norm_scnl_n(h.sta, sizeof(h.sta), h.net, sizeof(h.net),
                               h.loc, sizeof(h.loc), h.chan, sizeof(h.chan),
                               s_sta, s_net, s_loc, s_chan) != 0 ||
            strlen(s_sta) >= sizeof(h.sta) || strlen(s_net) >= sizeof(h.net) ||
            strlen(s_loc) >= sizeof(h.loc) || strlen(s_chan) >= sizeof(h.chan)) {
            nskip++;
            continue;
        }
        if (wstore_normalize_samples(&h, raw, &conv) != 0) { nskip++; continue; }

        snprintf(h.sta,  sizeof(h.sta),  "%s", s_sta);
        snprintf(h.net,  sizeof(h.net),  "%s", s_net);
        snprintf(h.loc,  sizeof(h.loc),  "%s", s_loc);
        snprintf(h.chan, sizeof(h.chan), "%s", s_chan);
        memcpy(h.datatype, "i4", 3);

        for (int i = 0; i < ne; i++) {
            if (!strcmp(ents[i].sta, s_sta) && !strcmp(ents[i].net, s_net) &&
                !strcmp(ents[i].loc, s_loc) && !strcmp(ents[i].chan, s_chan)) {
                e = &ents[i];
                break;
            }
        }
        if (!e) {
            if (ne == cap) {
                CEntry *ne_arr;
                cap = cap ? cap * 2 : 8;
                ne_arr = (CEntry *)realloc(ents, (size_t)cap * sizeof(*ents));
                if (!ne_arr) { free(conv); free(raw); free(ents); fclose(f); return 1; }
                ents = ne_arr;
            }
            e = &ents[ne++];
            snprintf(e->sta,  sizeof(e->sta),  "%s", s_sta);
            snprintf(e->net,  sizeof(e->net),  "%s", s_net);
            snprintf(e->loc,  sizeof(e->loc),  "%s", s_loc);
            snprintf(e->chan, sizeof(e->chan), "%s", s_chan);
            if (wstore_writer_open(&e->w, root, s_sta, s_net, s_loc, s_chan) != 0) {
                fprintf(stderr, "wstore_import: no se pudo abrir writer\n");
                ne--;
                free(conv);
                for (int i = 0; i < ne; i++) wstore_writer_close(ents[i].w);
                free(ents);
                free(raw);
                fclose(f);
                return 1;
            }
        }
        if (wstore_writer_append(e->w, &h, conv) != 0) nskip++;
        else nrec++;
        free(conv);
    }

    for (int i = 0; i < ne; i++) wstore_writer_close(ents[i].w);
    free(ents);
    free(raw);
    fclose(f);
    fprintf(stderr, "wstore_import: %ld registros, %ld omitidos\n", nrec, nskip);
    return 0;
}
