/*
 * hypodb_ingest — proceso EarthWorm: consume los anillos hipocentrales y los
 * escribe en PostgreSQL. Ver hypodb_ingest.h y hypodb.d.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "earthworm.h"
#include <earthworm_simple_funcs.h>
#include "transport.h"

#include "ewgui/db.h"
#include "hypodb_config.h"
#include "hypodb_ingest.h"

#ifndef INST_WILDCARD
#define INST_WILDCARD 0
#endif
#ifndef MOD_WILDCARD
#define MOD_WILDCARD 0
#endif

#define MAX_PER_RING      1000
#define MAX_PICK_PER_RING 4096

static void dispatch(HypodbState *st, const MSG_LOGO *logo, unsigned char t_arc,
                     unsigned char t_mag, int history, const char *buf,
                     long size)
{
    if (logo->type == t_arc) {
        /* El mod lo pone SIEMPRE el productor (GetModId de su .d). Si llega 0
           es un mensaje mal formado: se descarta, no se inventa un id. */
        if (!logo->mod) {
            logit("e", "hypodb_ingest: ARC con mod=0 en el logo, descartado\n");
            return;
        }
        hypodb_feed_arc(st, buf, (size_t)size, (int)logo->mod, history);
    } else if (logo->type == t_mag) {
        hypodb_feed_mag(st, buf, (size_t)size);
    }
}

/*
 * startstop pide la parada de DOS maneras: pone `TERMINATE` en el anillo, o pone
 * el PID del modulo para pararlo solo a el. Hay que mirar las dos (es lo que
 * hacen csnloc, csnmags, hyp2000_ring y nlloc_ring), y hay que mirarlas TAMBIEN
 * dentro del drenado: el cuerpo de este bucle puede procesar hasta 3x1000
 * mensajes con escrituras a la BD, y startstop solo espera 5 s antes de matar el
 * proceso a la fuerza ("did not self-terminate in 5 sec; terminating it!").
 * Medido 2026-10-14: con solo `!= TERMINATE` y el chequeo al tope, un reinicio
 * del modulo acababa en SIGKILL.
 */
static int terminate_requested(SHM_INFO *r, long mypid)
{
    int flag = tport_getflag(r);

    return flag == TERMINATE || flag == (int)mypid;
}

static void maybe_heartbeat(SHM_INFO *ring, unsigned char inst_id,
                            unsigned char mod_id, unsigned char t_hb,
                            long mypid, time_t *last_hb, int interval)
{
    time_t now;
    MSG_LOGO hblogo;
    char msg[64];
    int len;

    if (interval <= 0 || !mod_id || !t_hb)
        return;
    now = time(NULL);
    if (*last_hb != 0 && (now - *last_hb) < interval)
        return;
    *last_hb = now;
    hblogo.instid = inst_id;
    hblogo.mod = mod_id;
    hblogo.type = t_hb;
    len = snprintf(msg, sizeof msg, "%ld %ld\n", (long)now, mypid);
    if (len > 0)
        tport_putmsg(ring, &hblogo, (long)len, msg);
}

/* Lee el siguiente mensaje del anillo:
 *   1 = mensaje valido en buf[0..size] (incluye GET_MISS y GET_NOTRACK)
 *   0 = anillo vacio (GET_NONE) o error fatal de cabecera
 *  -1 = mensaje descartado por tamano (GET_TOOBIG), seguir drenando */
static int ring_pull(SHM_INFO *ring, const char *rname, MSG_LOGO *req,
                     short nreq, MSG_LOGO *logo, long *size,
                     char *buf, long bufsz, int debug)
{
    int rc = tport_getmsg(ring, req, nreq, logo, size, buf, bufsz - 1);

    if (rc == GET_NONE)
        return 0;
    if (rc == GET_OK)
        return 1;
    if (rc == GET_MISS || rc == GET_NOTRACK) {
        if (debug)
            logit("et", "hypodb_ingest: %s en %s (type=%u mod=%u)\n",
                  rc == GET_MISS ? "GET_MISS" : "GET_NOTRACK",
                  rname, (unsigned)logo->type, (unsigned)logo->mod);
        return 1;
    }
    if (rc == GET_TOOBIG) {
        logit("et", "hypodb_ingest: GET_TOOBIG en %s (size=%ld > %ld), descartado\n",
              rname, *size, bufsz - 1);
        return -1;
    }
    logit("et", "hypodb_ingest: error tport_getmsg=%d en %s\n", rc, rname);
    return 0;
}

int main(int argc, char **argv)
{
    HypodbConfig   cfg;
    HypodbState   *st;
    EwGuiDbConfig  dbcfg;
    EwGuiDb       *db = NULL;
    unsigned char  my_mod_id = 0, inst_id = 0;
    unsigned char  t_arc, t_mag, t_pick, t_hb = 0;
    SHM_INFO       r[3], r_pick;   /* [0]=InRing [1]=InRingRef [2]=InRingConf */
    long           r_keys[3] = { -1, -1, -1 }, pick_key = -1;
    MSG_LOGO       logos[2], plogo, logo;
    const char    *ring_names[3];
    int            nring = 2;
    long           bufsz = 65536 + 1, size;   /* +1: los parsers exigen NUL final */
    char          *buf;
    time_t         last_retry, last_hb = 0;
    long           mypid = (long)getpid();

    if (argc != 2) {
        fprintf(stderr, "Uso: hypodb_ingest <hypodb.d>\n");
        return 1;
    }
    if (hypodb_config_load(&cfg, argv[1]) != 0) {
        fprintf(stderr, "hypodb_ingest: error de config %s\n", argv[1]);
        return 1;
    }
    if (GetModId(cfg.my_module_id, &my_mod_id) != 0) {
        logit_init(argv[1], 0, 1024, cfg.log_file);
        logit("e", "hypodb_ingest: MyModuleId desconocido <%s>\n",
              cfg.my_module_id);
        return 1;
    }
    /* Log propio en EW_LOG (`hypodb_ingest_<fecha>.log`), con el modo que pide
       `LogFile` en el .d. Mismo patron que csnhypodbp/csnrv/csntvp
       (`logit_init(argv[1], mid, 1024, LogFile)`). Sin esto el modulo era MUDO: sus
       mensajes iban a stderr, que startstop comparte y `ew_monitor.sh` trunca en
       cada arranque, asi que un fallo (p. ej. el SIGABRT por desbordar el array
       de canales) no dejaba ni una linea que mirar. */
    logit_init(argv[1], (short)my_mod_id, 1024, cfg.log_file);
    if (GetLocalInst(&inst_id) != 0 ||
        GetType("TYPE_HEARTBEAT", &t_hb) != 0 ||
        GetType("TYPE_HYP2000ARC", &t_arc) != 0 ||
        GetType("TYPE_MAGNITUDE", &t_mag) != 0 ||
        GetType("TYPE_PICK_SCNL", &t_pick) != 0) {
        logit("e", "hypodb_ingest: instalacion o tipos EW desconocidos\n");
        return 1;
    }

    /* Resolver TODAS las claves y reservar memoria ANTES del primer tport_attach
       para no dejar PIDs huerfanos en SHM_FLAG si falla la inicializacion. */
    ring_names[0] = cfg.in_ring;
    ring_names[1] = cfg.in_ring_ref;
    ring_names[2] = cfg.in_ring_conf;
    for (int i = 0; i < 2; i++) {
        r_keys[i] = GetKey((char *)ring_names[i]);
        if (r_keys[i] == -1) {
            logit("e", "hypodb_ingest: anillo invalido <%s>\n",
                  ring_names[i]);
            return 1;
        }
    }
    pick_key = GetKey(cfg.in_pick_ring);
    if (pick_key == -1) {
        logit("e", "hypodb_ingest: anillo invalido <%s>\n",
              cfg.in_pick_ring);
        return 1;
    }
    /* Anillo de CONFIRMACIONES (opcional): por ahi llega el ARC que la GUI
       publica en cada `Confirm`, y cada uno se guarda como fila `origin`
       propia (`<event>:<mod>:<version>`). Sin el, el modulo arranca igual. */
    if (cfg.in_ring_conf[0]) {
        r_keys[2] = GetKey(cfg.in_ring_conf);
        if (r_keys[2] == -1) {
            logit("e", "hypodb_ingest: anillo invalido <%s>: las confirmaciones no se persistiran\n",
                  cfg.in_ring_conf);
        } else {
            nring = 3;
        }
    } else {
        logit("e", "hypodb_ingest: sin InRingConf: las confirmaciones no se persistiran\n");
    }

    buf = malloc((size_t)bufsz);
    if (!buf)
        return 1;
    st = hypodb_state_new(&cfg);
    if (!st) {
        free(buf);
        return 1;
    }

    for (int i = 0; i < nring; i++)
        tport_attach(&r[i], r_keys[i]);
    tport_attach(&r_pick, pick_key);

    logos[0].instid = INST_WILDCARD;
    logos[0].mod = MOD_WILDCARD;
    logos[0].type = t_arc;
    logos[1].instid = INST_WILDCARD;
    logos[1].mod = MOD_WILDCARD;
    logos[1].type = t_mag;
    plogo.instid = INST_WILDCARD;
    plogo.mod = MOD_WILDCARD;
    plogo.type = t_pick;

    /* Purga inicial de los anillos hypo: arrancamos en el presente
       (!= GET_NONE para no detenerse ante un GET_MISS o GET_TOOBIG). */
    for (int i = 0; i < nring; i++)
        while (tport_getmsg(&r[i], logos, 2, &logo, &size, buf, bufsz - 1)
                   != GET_NONE)
            ;

    maybe_heartbeat(&r[0], inst_id, my_mod_id, t_hb, mypid, &last_hb,
                    cfg.heartbeat_int);

    const char *db_src = cfg.db_env_file[0] ? cfg.db_env_file : argv[1];

    if (ewguidb_config_load(db_src, &dbcfg) == 0) {
        hypodb_state_set_ingest_local(st, dbcfg.ingest_local_solutions);
        if (ewguidb_open(&dbcfg, &db) == 0) {
            hypodb_state_set_db(st, db);
            if (hypodb_state_ingest_local(st))
                hypodb_load_from_db(st);
        } else {
            logit("e", "hypodb_ingest: no conecta a la BD (%s:%s/%s): %s\n",
                  dbcfg.host, dbcfg.port, dbcfg.name, ewguidb_last_error(db));
            ewguidb_close(db);
            db = NULL;
        }
    } else {
        logit("e", "hypodb_ingest: no se pudo leer config de BD en %s\n", db_src);
    }

    logit("et", "hypodb_ingest: %s + %s%s%s + %s -> BD (%s)\n",
          cfg.in_ring, cfg.in_ring_ref,
          nring > 2 ? " + " : "", nring > 2 ? cfg.in_ring_conf : "",
          cfg.in_pick_ring,
          hypodb_state_ingest_local(st)
              ? "IngestLocalSolutions=1: modo servidor"
              : "IngestLocalSolutions=0: modo estacion, sin ingesta automatica local");

    last_retry = time(NULL);
    while (!terminate_requested(&r[0], mypid)) {
        int any = 0;

        maybe_heartbeat(&r[0], inst_id, my_mod_id, t_hb, mypid, &last_hb,
                        cfg.heartbeat_int);

        /* PICK_RING PRIMERO: `is_manual_pick` solo conoce las picadas ya vistas,
           y el ARC de una confirmacion se escribe con `pick_status` a partir de
           ellas (la GUI publica picks y confirmacion en el mismo instante). */
        {
            int n = 0, pull;
            while (n < MAX_PICK_PER_RING &&
                   !terminate_requested(&r[0], mypid) &&
                   (pull = ring_pull(&r_pick, cfg.in_pick_ring, &plogo, 1,
                                     &logo, &size, buf, bufsz, cfg.debug)) != 0) {
                any = 1;
                n++;
                if (pull < 0 || size < 0 || size >= bufsz)
                    continue;
                buf[size] = '\0';
                hypodb_feed_pick(st, buf, (size_t)size);
            }
        }
        for (int i = 0; i < nring; i++) {
            int n = 0, pull;
            while (n < MAX_PER_RING &&
                   !terminate_requested(&r[0], mypid) &&
                   (pull = ring_pull(&r[i], ring_names[i], logos, 2,
                                     &logo, &size, buf, bufsz, cfg.debug)) != 0) {
                any = 1;
                n++;
                if ((n % 100) == 0)
                    maybe_heartbeat(&r[0], inst_id, my_mod_id, t_hb, mypid,
                                    &last_hb, cfg.heartbeat_int);
                if (pull < 0 || size < 0 || size >= bufsz)
                    continue;
                /* El buffer del anillo NO viene terminado en NUL, y los parsers
                   lo exigen (rd_mag, sscanf, csnhypodbp_parse_solution). */
                buf[size] = '\0';
                if (i == 2) {
                    /* Confirmacion: fila `origin` propia e inmutable. */
                    if (!logo.mod) {
                        logit("e", "hypodb_ingest: confirmacion con mod=0 en el "
                                   "logo, descartada\n");
                    } else {
                        hypodb_feed_confirmed(st, buf, (size_t)size,
                                              (int)logo.mod);
                    }
                } else {
                    /* InRingRef (i == 1) solo lo escriben los localizadores con
                       live_usage=1: cada pasada valida se conserva como fila
                       propia. InRing (i == 0) es csnloc y mantiene una fila viva
                       por (evento, mod). */
                    int history = (i == 1);
                    dispatch(st, &logo, t_arc, t_mag, history, buf, size);
                }
            }
        }

        if (db && !ewguidb_is_ok(db)) {
            logit("et", "hypodb_ingest: conexion a BD perdida (%s), se reintentara\n",
                  ewguidb_last_error(db));
            hypodb_state_set_db(st, NULL);
            ewguidb_close(db);
            db = NULL;
            last_retry = time(NULL);
        }
        if (!db && time(NULL) - last_retry >= 10) {
            last_retry = time(NULL);
            if (ewguidb_config_load(db_src, &dbcfg) == 0 &&
                ewguidb_open(&dbcfg, &db) == 0) {
                hypodb_state_set_ingest_local(st, dbcfg.ingest_local_solutions);
                hypodb_state_set_db(st, db);
                if (hypodb_state_ingest_local(st))
                    hypodb_load_from_db(st);
                logit("et", "hypodb_ingest: BD conectada\n");
            } else {
                ewguidb_close(db);
                db = NULL;
            }
        }
        if (!any)
            usleep(20000);
    }

    for (int i = 0; i < nring; i++)
        tport_detach(&r[i]);
    tport_detach(&r_pick);
    hypodb_state_free(st);
    if (db)
        ewguidb_close(db);
    free(buf);
    return 0;
}
