#ifndef EWGUI_DB_H
#define EWGUI_DB_H

#include <stddef.h>

/*
 * Acceso a PostgreSQL (información hipocentral), sin GTK.
 * Usa libpq y el esquema de `db/schema.sql` (event/origin/pick/magnitude/
 * station_magnitude/tensor).
 *
 * Configuración centralizada en `hypodb.d` (claves `DbHost`, `DbPort`,
 * `DbName`, `DbUser`, `DbPassword`, `IngestLocalSolutions`), con soporte
 * compatible para formato `KEY=VALUE` y precedencia de variables de entorno
 * (`DB_HOST`, `DB_PORT`, `DB_NAME`, `DB_USER`, `DB_PASSWORD`,
 * `INGEST_LOCAL_SOLUTIONS`). Las fechas se manejan como texto ISO-8601 en UTC
 * ("YYYY-MM-DD HH:MM:SS.sss+00").
 */

#define EWGUIDB_NOTIFY_CHANNEL "ew_hypodb_events"

/* --- Configuración -------------------------------------------------------- */

typedef struct {
    char host[64];
    char port[16];
    char name[64];
    char user[64];
    char password[128];
    int  ingest_local_solutions; /* 1 = escribe soluciones auto locales; 0 = solo lectura + Confirm manual */
} EwGuiDbConfig;

/*
 * Carga credenciales y política de escritura desde `cfgfile` (formato `.d` de
 * EarthWorm `DbHost ...` o formato `.env` `DB_HOST=...`; `#` comentarios;
 * comillas simples/dobles opcionales). Si `cfgfile` es NULL, vacío o `"1"`,
 * resuelve `$EW_PARAMS/hypodb.d` (o `./hypodb.d` si `EW_PARAMS` no está
 * definido). Para cada clave, la variable de entorno homónima (`DB_*`,
 * `INGEST_LOCAL_SOLUTIONS`) tiene precedencia.
 * Devuelve 0 si OK; -1 si falta alguna clave obligatoria o hay error.
 */
int ewguidb_config_load(const char *cfgfile, EwGuiDbConfig *out);
int ewguidb_config_load_default(EwGuiDbConfig *out);

/* --- Conexión ------------------------------------------------------------- */

typedef struct EwGuiDb EwGuiDb;

/* Abre la conexión (fija la sesión en UTC). Devuelve 0 si OK; -1 (error en ewguidb_last_error). */
int  ewguidb_open(const EwGuiDbConfig *cfg, EwGuiDb **out);
void ewguidb_close(EwGuiDb *db);

/* 1 si la conexión sigue activa (CONNECTION_OK), 0 si cayó o es NULL. */
int  ewguidb_is_ok(const EwGuiDb *db);

/* Si la conexión cayó, intenta PQreset + SET TIME ZONE 'UTC'. 0 si OK, -1 si sigue caída. */
int  ewguidb_ping_or_reset(EwGuiDb *db);

/* Último error (de conexión o de la última sentencia). Nunca NULL. */
const char *ewguidb_last_error(const EwGuiDb *db);

/* Ejecuta SQL sin parámetros (uso administrativo/tests). 0 si OK, -1 si error. */
int ewguidb_exec(EwGuiDb *db, const char *sql);

/* --- Sincronización en vivo (LISTEN / NOTIFY + marca de cambio) ----------- */

/* Emite NOTIFY ew_hypodb_events con `event_id` (opcional). 0 si OK, -1 error. */
int ewguidb_notify_event(EwGuiDb *db, const char *event_id);

/* Suscribe esta conexión a `LISTEN ew_hypodb_events` (se restaura sola tras
 * reconexión en ewguidb_ping_or_reset). 0 si OK, -1 si error. */
int ewguidb_listen_events(EwGuiDb *db);

/* Drena notificaciones pendientes sin bloquear:
 *   >0 = llegaron notificaciones (o la conexión acaba de reconectarse),
 *    0 = sin novedades,
 *   -1 = conexión caída / error. */
int ewguidb_poll_notifications(EwGuiDb *db);

/* Resumen compacto (MD5 hex) del estado reciente (`hours` h) en PostgreSQL
 * (eventos, preferidas, orígenes, magnitudes y tensores) para polling liviano
 * de respaldo sin recargar filas si no hubo cambios. 0 si OK, -1 si error. */
int ewguidb_query_watermark(EwGuiDb *db, int hours,
                            char *token_out, size_t token_sz);

/* --- Filas ---------------------------------------------------------------- */

typedef struct {
    char event_id[64];
    char event_type[32];
    int  felt;
    int  published;
    char preferred_origin_id[64];
    char preferred_magnitude_id[64];
} EwGuiEventRow;

typedef struct {
    char   origin_id[64];
    char   event_id[64];
    char   origin_time[40];      /* ISO-8601 UTC */
    double latitude;
    double longitude;
    double depth;
    char   author[64];
    char   software[64];
    char   location_algorithm[64];
    char   velocity_model[64];
    double azimuthal_gap;
    int    station_count;
    double standard_error;
    char   status[32];
    char   creation_time[40];    /* ISO-8601 UTC: cuando se creo la solucion en la BD */
} EwGuiOriginRow;

typedef struct {
    char   pick_id[64];
    char   origin_id[64];
    char   channel[64];
    char   pick_time[40];        /* ISO-8601 UTC */
    char   phase[16];
    double weight;
    char   pick_status[16];
    double residual;             /* columna `uncertainty`: residual del localizador */
} EwGuiPickRow;

typedef struct {
    char   magnitude_id[64];
    char   origin_id[64];
    double magnitude_value;
    char   magnitude_type[16];
    double mag_uncertainty;
    char   calculation_method[64];
    int    station_count;
} EwGuiMagRow;

typedef struct {
    char   tensor_id[64];
    char   origin_id[64];
    char   method[64];        /* de donde sale el mecanismo (p.ej. WPHASE) */
    char   mechanism[64];     /* texto libre (p.ej. WCMT) */
    double strike1, dip1, rake1;
    double strike2, dip2, rake2;
    double m_rr, m_tt, m_pp, m_rt, m_rp, m_tp;
    double scalar_moment;
    int    have_planes;       /* 0 = sin planos nodales: se escriben NULL */
} EwGuiTensorRow;

typedef struct {
    char   station_magnitude_id[64];
    char   magnitude_id[64];
    char   channel[64];
    double read_amplitude;
    double calculated_magnitude;
    char   amplitude_type[16];
} EwGuiStaMagRow;

/* --- Escritura ------------------------------------------------------------ */

/* INSERT ... ON CONFLICT (PK) DO NOTHING. 0 si OK, -1 si error. */
int ewguidb_upsert_event(EwGuiDb *db, const EwGuiEventRow *row);
int ewguidb_upsert_origin(EwGuiDb *db, const EwGuiOriginRow *row);
/* Igual pero sin pisar un origen ya existente (DO NOTHING): lo usa la GUI al
 * confirmar (crea el origen que falta; si ya está, no lo toca). */
int ewguidb_upsert_origin_if_absent(EwGuiDb *db, const EwGuiOriginRow *row);
int ewguidb_upsert_magnitude(EwGuiDb *db, const EwGuiMagRow *row);
/* Mecanismo focal + tensor de momento de un origen (fila de `tensor`). */
int ewguidb_upsert_tensor(EwGuiDb *db, const EwGuiTensorRow *row);

/* Reemplaza todas las filas hijas de `parent_id` (DELETE + INSERT). */
int ewguidb_replace_picks(EwGuiDb *db, const char *origin_id,
                          const EwGuiPickRow *rows, int n);
int ewguidb_replace_station_magnitudes(EwGuiDb *db, const char *magnitude_id,
                                       const EwGuiStaMagRow *rows, int n);

/* UPDATE de las soluciones preferidas de un evento. */
int ewguidb_set_preferred(EwGuiDb *db, const char *event_id,
                          const char *origin_id, const char *magnitude_id);
/* Solo `preferred_origin_id` (conserva la magnitud preferida). */
int ewguidb_set_preferred_origin(EwGuiDb *db, const char *event_id,
                                 const char *origin_id);

/* --- Lectura -------------------------------------------------------------- */

/*
 * Consultas: reservan un arreglo con malloc (liberar con ewguidb_rows_free).
 * Devuelven el número de filas (>=0) o -1 si error. `*out` queda NULL si n==0.
 */
int ewguidb_query_recent_events(EwGuiDb *db, int hours,
                                EwGuiEventRow **out, int *n);

/* Vista para mapas: evento con su origen y magnitud preferidos (join). */
typedef struct {
    char   event_id[64];
    char   origin_id[64];
    char   origin_time[40];
    double latitude;
    double longitude;
    double depth;
    double magnitude;
    char   magnitude_type[16];
} EwGuiMapEvent;

int ewguidb_query_map_events(EwGuiDb *db, int hours,
                             EwGuiMapEvent **out, int *n);

/*
 * Búsqueda hipocentral por rangos. `time_min`/`time_max` (ISO-8601 UTC) son
 * obligatorios; el resto de rangos son opcionales y se activan con `have_*`.
 * El filtro se aplica sobre el origen/magnitud PREFERIDOS del evento; un
 * evento sin magnitud preferida no entra en un rango de magnitud.
 * `limit <= 0` usa el default interno (1000). Devuelve filas o -1.
 */
typedef struct {
    const char *time_min;   /* ISO-8601 UTC, obligatorio */
    const char *time_max;   /* ISO-8601 UTC, obligatorio */
    int    have_lat;   double lat_min,   lat_max;
    int    have_lon;   double lon_min,   lon_max;
    int    have_depth; double depth_min, depth_max;
    int    have_mag;   double mag_min,   mag_max;
    int    limit;
} EwGuiSearchFilter;

int ewguidb_search_events(EwGuiDb *db, const EwGuiSearchFilter *f,
                          EwGuiMapEvent **out, int *n);
int ewguidb_query_origins(EwGuiDb *db, const char *event_id,
                          EwGuiOriginRow **out, int *n);
int ewguidb_query_picks(EwGuiDb *db, const char *origin_id,
                        EwGuiPickRow **out, int *n);
int ewguidb_query_magnitudes(EwGuiDb *db, const char *origin_id,
                             EwGuiMagRow **out, int *n);
int ewguidb_query_station_magnitudes(EwGuiDb *db, const char *magnitude_id,
                                     EwGuiStaMagRow **out, int *n);

void ewguidb_rows_free(void *rows);

#endif /* EWGUI_DB_H */
