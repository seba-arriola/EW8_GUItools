#include "hypodb_config.h"

#include <stdlib.h>
#include <string.h>

#include "ewgui/config.h"

int hypodb_config_load(HypodbConfig *cfg, const char *path)
{
    int has_direct_db, has_env_db;

    if (!cfg || !path)
        return -1;

    memset(cfg, 0, sizeof(*cfg));
    strcpy(cfg->in_pick_ring, "PICK_RING");
    cfg->db_port = 5435;
    cfg->ingest_local_solutions = 1;
    cfg->ingest_local_configured = 1;
    cfg->group_pick_tol_sec = 0.1;
    cfg->group_min_match_picks = 3;
    cfg->event_max_dt_sec = 300.0;
    cfg->event_load_hours = 24;
    cfg->pick_match_tol_sec = 0.05;
    cfg->heartbeat_int = 30;
    cfg->log_file = 1;
    cfg->debug = 0;

    EwKeySpec spec[] = {
        { "MyModuleId", EW_KEY_STR, cfg->my_module_id, sizeof(cfg->my_module_id), 1 },
        { "InRing", EW_KEY_STR, cfg->in_ring, sizeof(cfg->in_ring), 1 },
        { "InRingRef", EW_KEY_STR, cfg->in_ring_ref, sizeof(cfg->in_ring_ref), 1 },
        { "InRingConf", EW_KEY_STR, cfg->in_ring_conf, sizeof(cfg->in_ring_conf), 0 },
        { "InPickRing", EW_KEY_STR, cfg->in_pick_ring, sizeof(cfg->in_pick_ring), 0 },
        { "DbEnvFile", EW_KEY_STR, cfg->db_env_file, sizeof(cfg->db_env_file), 0 },
        { "DbHost", EW_KEY_STR, cfg->db_host, sizeof(cfg->db_host), 0 },
        { "DbPort", EW_KEY_INT, &cfg->db_port, 0, 0 },
        { "DbName", EW_KEY_STR, cfg->db_name, sizeof(cfg->db_name), 0 },
        { "DbUser", EW_KEY_STR, cfg->db_user, sizeof(cfg->db_user), 0 },
        { "DbPassword", EW_KEY_STR, cfg->db_password, sizeof(cfg->db_password), 0 },
        { "IngestLocalSolutions", EW_KEY_INT, &cfg->ingest_local_solutions, 0, 0 },
        { "GroupPickTolSec", EW_KEY_DBL, &cfg->group_pick_tol_sec, 0, 0 },
        { "GroupMinMatchPicks", EW_KEY_INT, &cfg->group_min_match_picks, 0, 0 },
        { "EventMaxDtSec", EW_KEY_DBL, &cfg->event_max_dt_sec, 0, 0 },
        { "EventLoadHours", EW_KEY_INT, &cfg->event_load_hours, 0, 0 },
        { "PickMatchTolSec", EW_KEY_DBL, &cfg->pick_match_tol_sec, 0, 0 },
        { "HeartBeatInt", EW_KEY_INT, &cfg->heartbeat_int, 0, 0 },
        { "LogFile", EW_KEY_INT, &cfg->log_file, 0, 0 },
        { "Debug", EW_KEY_INT, &cfg->debug, 0, 0 },
    };

    if (ewgui_config_load(path, spec, sizeof(spec) / sizeof(spec[0])) != 0)
        return -1;

    has_direct_db = (cfg->db_host[0] && cfg->db_name[0] &&
                     cfg->db_user[0] && cfg->db_password[0]);
    has_env_db = (getenv("DB_HOST") != NULL && getenv("DB_NAME") != NULL &&
                  getenv("DB_USER") != NULL && getenv("DB_PASSWORD") != NULL);
    if (!has_direct_db && !cfg->db_env_file[0] && !has_env_db)
        return -1;
    if (cfg->db_port <= 0 || cfg->db_port > 65535)
        return -1;
    if (cfg->ingest_local_solutions != 0 && cfg->ingest_local_solutions != 1)
        return -1;
    if (cfg->group_min_match_picks < 1 ||
        cfg->group_pick_tol_sec < 0.0 ||
        cfg->pick_match_tol_sec < 0.0 ||
        cfg->event_load_hours < 0 ||
        cfg->heartbeat_int < 0)
        return -1;
    return 0;
}
