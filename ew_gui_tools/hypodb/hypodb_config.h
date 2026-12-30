#ifndef HYPODB_CONFIG_H
#define HYPODB_CONFIG_H

/*
 * Configuración del ingester hypodb_ingest (archivo .d tipo EarthWorm).
 * Centraliza además la conexión PostgreSQL (`DbHost`, `DbPort`, `DbName`,
 * `DbUser`, `DbPassword`) y la política `IngestLocalSolutions` (1 = servidor
 * escribe soluciones automáticas locales; 0 = estación de trabajo no escribe
 * soluciones automáticas locales, solo lee de la BD y confirma manualmente).
 */
typedef struct {
    char   my_module_id[32];
    char   in_ring[32];        /* HYPO_RING      (asociador)                */
    char   in_ring_ref[32];    /* HYPO_RING_REF  (refinadores live_usage=1) */
    char   in_ring_conf[32];   /* HYPO_RING_REF2 (confirmaciones de la GUI) */
    char   in_pick_ring[32];   /* PICK_RING */
    char   db_env_file[512];   /* legado opcional (db.env) */
    char   db_host[64];
    int    db_port;
    char   db_name[64];
    char   db_user[64];
    char   db_password[128];
    int    ingest_local_solutions;
    int    ingest_local_configured;
    double group_pick_tol_sec;
    int    group_min_match_picks;
    double event_max_dt_sec;   /* ventana de la guarda anti-fusión por qid (s) */
    int    event_load_hours;
    double pick_match_tol_sec;
    int    heartbeat_int;
    int    log_file;
    int    debug;
} HypodbConfig;

/* Devuelve 0 si OK, -1 si falta una clave obligatoria o hay error de parseo. */
int hypodb_config_load(HypodbConfig *cfg, const char *path);

#endif /* HYPODB_CONFIG_H */
