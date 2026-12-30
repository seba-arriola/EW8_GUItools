/***********************************************************************
 *                           csnstaevdisp                             *
 *                                                                     *
 *  Network and seismicity viewer. Loads the station list and the      *
 *  quake history file and renders them on an equirectangular map      *
 *  image, with zoom and pan. Station triangles are colored by         *
 *  elevation and quakes are drawn as red circles scaled by            *
 *  magnitude.                                                         *
 *                                                                     *
 *  Usage: csnstaevdisp <configfile.d>                                *
 ***********************************************************************/

#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <adwaita.h>
#include "ewgui/ring.h"
#include "ewgui/geo.h"
#include "ewgui/actions.h"
#include "ewgui/view.h"
#include "ewgui/export.h"
#include "ewgui/sta.h"
#include "ewgui/overlay.h"
#include "ewgui/overlay_ui.h"
#include "ewgui/menu_ui.h"
#include "ewgui/config.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#include <locale.h>

/* Earthworm headers */
#pragma warning(disable: 4005)
#include <earthworm.h>
#include <transport.h>
#include <kom.h>

#include "ewgui/db.h"

#define MAX_STR 256
#define MAX_QUAKES 1000
#define MAX_ESTA 512

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* --- MODULE CONFIGURATION --- */
char MyModName[MAX_STR] = "MOD_STAEVDISP";   /* Earthworm module name */
char RingName[MAX_STR] = "HYPO_RING";        /* hypo solutions ring */
char StaFile[MAX_STR] = "";                  /* station list file (con lat/lon/elev) */
char DbEnvFile[MAX_STR] = "hypodb.d";        /* credenciales PostgreSQL (hypodb.d) */
int  g_db_hours = 24;                        /* ventana de historial (horas) */
char MapImageFile[MAX_STR] = "";             /* base map image file */
int  HeartBeatInt = 30;                      /* heartbeat interval (seconds) */
int  LogFile = 1;                            /* 1 = write log to disk */

/* PARAMETER: Size of the station triangles (Mandatorily read from the .d) */
double g_station_size = 5.0;                 /* size of the station triangles (from the .d) */

/* --- Overlay de líneas (claves opcionales del .d) --- */
static char     g_overlay_files[EWGUI_OVERLAY_MAX_FILES][MAX_STR];
static int      g_overlay_nfiles = 0;
typedef struct { char layer[EWGUI_OVERLAY_NAME_MAX]; char hex[8]; } OverlayColorSpec;
static OverlayColorSpec g_overlay_colors[EWGUI_OVERLAY_MAX_FILES];
static int      g_overlay_ncolors = 0;
static double   g_overlay_width = 0.0;
static char     g_overlay_hides[EWGUI_OVERLAY_MAX_FILES][EWGUI_OVERLAY_NAME_MAX];
static int      g_overlay_nhides = 0;
static EwOverlay *g_overlay = NULL;

pid_t MyPid;                                 /* this process id */
unsigned char TypeHeartBeat = 0;             /* TYPE_HEARTBEAT */
unsigned char TypeError = 0;                 /* TYPE_ERROR */
unsigned char MyModId = 0;                   /* Earthworm module id */
unsigned char MyInstId = 0;                  /* Earthworm installation id */
SHM_INFO Region;                             /* transport region of the input ring */

/* --- DATA STRUCTURES --- */
typedef struct {
    double lat;
    double lon;
    double mag;
    int qid;
} QUAKE_MARKER;

QUAKE_MARKER QuakeList[MAX_QUAKES];          /* quakes read from the database */
int NumQuakes = 0;                           /* number of loaded quakes */
static EwGuiDb *g_db = NULL;                 /* conexión a la BD hipocentral */

/* Estacion del visor: solo lo necesario para dibujar los triangulos. */
typedef struct {
    char   sta[16];
    double lat;
    double lon;
    double elev_m;
} STATION_MARK;

STATION_MARK *StaArray = NULL;               /* station array (loader propio) */
int NumEstaciones = 0;                       /* number of loaded stations */
double g_min_elev = 99999.0;                 /* minimum elevation for the color gradient */
double g_max_elev = -99999.0;                /* maximum elevation for the color gradient */

time_t last_file_mod_time = 0;               /* (obsoleto: historial desde BD) */
GdkPixbuf *g_map_pixbuf = NULL;              /* base map image */

/* --- Map Zoom and Pan Control Variables --- */
double g_map_zoom = 2.0;                     /* map zoom factor */
double g_map_pan_x = 0.0;                    /* horizontal pan offset (pixels) */
double g_map_pan_y = 0.0;                    /* vertical pan offset (pixels) */
gboolean g_is_dragging = FALSE;              /* left button dragging the map */
double g_last_mouse_x = 0.0;                 /* last mouse x during a drag */
double g_last_mouse_y = 0.0;                 /* last mouse y during a drag */

/* Control of the Events to Display */
int g_max_events_display = 10;               /* number of quakes to draw */

/* Interface Widgets */
EwGuiCanvas *map_canvas;

static GApplication *g_app = NULL;   /* para salir desde el timer de Earthworm */

/* --------------------------------------------------------------------
 * EARTHWORM CONFIGURATION READING
 * -------------------------------------------------------------------- */
 /***********************************************************************
  *                            ReadConfig()                             *
  *             Reads the module command file with kom.c, loading the   *
  *             module, ring, station files, quake history and the map, *
  *             and the mandatory StationSize parameter.                *
  *               0 on success, -1 if a parameter is missing or bad.    *
  ***********************************************************************/

int ReadConfig(char *configfile) {
    /* Parametros obligatorios: MyModuleId, RingName, HeartBeatInt, LogFile,
       MapImageFile, StaFile, StationSize (DbEnvFile es opcional -> hypodb.d). */
    int ncommand = 7, nmiss = 0, i;
    char init[10] = {0};
    char *com, *str;

    if (!k_open(configfile)) {
        fprintf(stderr, "csnstaevdisp: Error opening config file <%s>\n", configfile);
        return -1;
    }

    while (k_rd()) {
        com = k_str();
        if (!com || com[0] == '#') continue;

        if (k_its("MyModuleId")) { str = k_str(); if (str) strcpy(MyModName, str); init[0] = 1; } 
        else if (k_its("RingName")) { str = k_str(); if (str) strcpy(RingName, str); init[1] = 1; } 
        else if (k_its("HeartBeatInt")) { HeartBeatInt = k_int(); init[2] = 1; } 
        else if (k_its("LogFile")) { LogFile = k_int(); init[3] = 1; } 
        else if (k_its("DbEnvFile")) { str = k_str(); if (str) strcpy(DbEnvFile, str); } 
        else if (k_its("DbHistoryHours")) { g_db_hours = k_int(); }
        else if (k_its("MapImageFile")) { str = k_str(); if (str) strcpy(MapImageFile, str); init[4] = 1; } 
        else if (k_its("StaFile")) { str = k_str(); if (str) strcpy(StaFile, str); init[5] = 1; }
        /* Now it is MANDATORY to ensure Earthworm does not ignore it */
        else if (k_its("StationSize")) { g_station_size = k_val(); init[6] = 1; }
        else if (k_its("OverlayFile")) {
            str = k_str();
            if (str && g_overlay_nfiles < EWGUI_OVERLAY_MAX_FILES)
                snprintf(g_overlay_files[g_overlay_nfiles++], MAX_STR, "%s", str);
        }
        else if (k_its("OverlayColor")) {
            str = k_str();
            if (str && g_overlay_ncolors < EWGUI_OVERLAY_MAX_FILES) {
                char *hex = k_str();
                if (hex) {
                    OverlayColorSpec *oc = &g_overlay_colors[g_overlay_ncolors++];
                    snprintf(oc->layer, sizeof oc->layer, "%s", str);
                    snprintf(oc->hex, sizeof oc->hex, "%s", hex);
                }
            }
        }
        else if (k_its("OverlayWidth")) { g_overlay_width = k_val(); }
        else if (k_its("OverlayHide")) {
            /* OPCIONAL y repetible: <capa> que no se dibuja. */
            str = k_str();
            if (str && g_overlay_nhides < EWGUI_OVERLAY_MAX_FILES)
                snprintf(g_overlay_hides[g_overlay_nhides++], EWGUI_OVERLAY_NAME_MAX, "%s", str);
        }
        else { continue; }
        
        if (k_err()) {
            fprintf(stderr, "csnstaevdisp: Error parsing <%s> in <%s>\n", com, configfile);
            return -1;
        }
    }
    for (i = 0; i < ncommand; i++) if (!init[i]) nmiss++;
    k_close();
    if (nmiss > 0) {
        fprintf(stderr, "csnstaevdisp: ERROR, missing parameters (e.g. StationSize) in <%s>\n", configfile);
        return -1;
    }
    return 0;
}

/* Overlays: carga los archivos .lines del .d y aplica overrides de
 * color/ancho/visibilidad (stderr). */
static void LoadOverlays(void) {
    int i;
    if (g_overlay) { ewgui_overlay_free(g_overlay); g_overlay = NULL; }
    if (g_overlay_nfiles == 0) return;
    g_overlay = ewgui_overlay_new();
    if (!g_overlay) return;
    for (i = 0; i < g_overlay_nfiles; i++) {
        if (ewgui_overlay_append(g_overlay, g_overlay_files[i]) != 0)
            fprintf(stderr, "csnstaevdisp: no se pudo cargar overlay %s\n", g_overlay_files[i]);
    }
    if (g_overlay_width > 0.0) ewgui_overlay_set_global_width(g_overlay, g_overlay_width);
    for (i = 0; i < g_overlay_ncolors; i++) {
        double rgb[3];
        if (ewgui_parse_hex_color(g_overlay_colors[i].hex, rgb) == 0)
            ewgui_overlay_set_color(g_overlay, g_overlay_colors[i].layer, rgb);
        else
            fprintf(stderr, "csnstaevdisp: OverlayColor %s: hex invalido '%s'\n",
                    g_overlay_colors[i].layer, g_overlay_colors[i].hex);
    }
    for (i = 0; i < g_overlay_nhides; i++) {
        if (ewgui_overlay_set_visible(g_overlay, g_overlay_hides[i], 0) == 0)
            fprintf(stderr, "csnstaevdisp: OverlayHide %s: no existe esa capa\n",
                    g_overlay_hides[i]);
    }
}

 /***********************************************************************
  *                              Status()                               *
  *             Sends a heartbeat or error message to the input ring so *
  *             startstop knows the module is alive.                    *
  *               Nothing.                                              *
  ***********************************************************************/

void Status(unsigned char type, short ierr, char *note) {
    MSG_LOGO logo; char msg[256]; time_t t;
    logo.instid = MyInstId; logo.mod = MyModId; logo.type = type;
    time(&t);
    if (type == TypeHeartBeat) sprintf(msg, "%ld %d\n", (long) t, MyPid);
    else if (type == TypeError) {
        sprintf(msg, "%ld %hd %s\n", (long) t, ierr, note);
        logit("et", "csnstaevdisp: Error: %s\n", note);
    }
    tport_putmsg(&Region, &logo, strlen(msg), msg);
}

 /***********************************************************************
  *                        ConnectToEarthworm()                         *
  *             Resolves the ring key, the installation and module      *
  *             ids and the message types, and attaches to the input    *
  *             ring.                                                   *
  *               Nothing; exits if the ring is not registered.         *
  ***********************************************************************/

void ConnectToEarthworm() {
    long RingKey = GetKey(RingName);
    
    if (RingKey == -1) { printf("Error: Invalid ring <%s>.\n", RingName); exit(-1); }
    
    if (GetLocalInst(&MyInstId) != 0) MyInstId = 0;
    if (GetModId(MyModName, &MyModId) != 0) {
        if (GetModId("MOD_WILDCARD", &MyModId) != 0) MyModId = 0;
    }
    
    if (GetType("TYPE_HEARTBEAT", &TypeHeartBeat) != 0) TypeHeartBeat = 0; 
    if (GetType("TYPE_ERROR", &TypeError) != 0) TypeError = 0; 
    
    tport_attach(&Region, RingKey);
    printf("=== CONNECTED TO %s ===\n", RingName);
}

 /***********************************************************************
  *                        ew_background_tasks()                        *
  *             Periodic GTK timeout: sends heartbeats and exits the    *
  *             main loop when the ring signals termination.            *
  *               G_SOURCE_REMOVE on termination, else CONTINUE.        *
  ***********************************************************************/

gboolean ew_background_tasks(gpointer user_data) {
    static EwGuiHeartbeat hb = {0};
    time_t timeNow; time(&timeNow);
    if (ewgui_heartbeat_due(&hb, (double)timeNow, HeartBeatInt)) {
        Status(TypeHeartBeat, 0, "");
    }

    if (ewgui_ring_should_quit(&Region, MyPid)) {
        printf("csnstaevdisp: Termination signal received. Closing...\n");
        if (g_app) g_application_quit(g_app);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

/* --------------------------------------------------------------------
 * LOADING OF STATIC AND DYNAMIC DATA
 * -------------------------------------------------------------------- */
 /***********************************************************************
  *                           LoadStations()                            *
  *             Loads the station list from the .sta files and scans the*
  *             minimum and maximum elevations for the color gradient.  *
  *               Nothing; prints an error if the station list fails.   *
  ***********************************************************************/

/* Parsea una linea del station file: Sta Net Chan Loc Lat Lon Elev Sens. */
static int parse_station_line(const char *line, STATION_MARK *s) {
    EwStation st;
    if (ewgui_sta_parse_line(line, &st) != 0) return -1;
    snprintf(s->sta, sizeof(s->sta), "%s", st.sta);
    s->lat    = st.lat;
    s->lon    = st.lon;
    s->elev_m = st.elev_m;
    return 0;
}

void LoadStations() {
    FILE *f;
    char line[512];

    StaArray = (STATION_MARK *) calloc(MAX_ESTA, sizeof(STATION_MARK));
    if (StaArray == NULL) {
        fprintf(stderr, ">> FATAL: Could not allocate memory for StaArray.\n");
        exit(-1);
    }

    f = fopen(StaFile, "r");
    if (f == NULL) {
        fprintf(stderr, ">> Error opening station file <%s>.\n", StaFile);
        return;
    }

    NumEstaciones = 0;
    while (fgets(line, sizeof(line), f) && NumEstaciones < MAX_ESTA) {
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#' || *p == '\n') continue;
        if (parse_station_line(p, &StaArray[NumEstaciones]) == 0)
            NumEstaciones++;
    }
    fclose(f);

    printf(">> Loaded %d stations to plot (Size: %.1f px).\n", NumEstaciones, g_station_size);

    /* Scan minimum and maximum elevations for the color gradient */
    for (int i = 0; i < NumEstaciones; i++) {
        if (StaArray[i].elev_m < g_min_elev) g_min_elev = StaArray[i].elev_m;
        if (StaArray[i].elev_m > g_max_elev) g_max_elev = StaArray[i].elev_m;
    }
    /* Fallback if all stations have the same elevation */
    if (g_min_elev >= g_max_elev) { g_min_elev = 0.0; g_max_elev = 1000.0; }
}

 /***********************************************************************
  *                         LoadQuakeHistory()                          *
  *             Reads the quake history file and fills the quake marker *
  *             array with the latitude, longitude, magnitude and id of *
  *             each event.                                             *
  *               Nothing.                                              *
  ***********************************************************************/

void LoadQuakeHistory() {
    EwGuiMapEvent *evs = NULL;
    int n = 0, i;

    NumQuakes = 0;
    if (!g_db) return;
    if (ewguidb_query_map_events(g_db, g_db_hours, &evs, &n) < 0) return;

    for (i = 0; i < n && NumQuakes < MAX_QUAKES; i++) {
        double lon = evs[i].longitude;
        if (lon > 180.0) lon -= 360.0;      /* -180..180 */

        QuakeList[NumQuakes].lat = evs[i].latitude;
        QuakeList[NumQuakes].lon = lon;
        QuakeList[NumQuakes].mag = evs[i].magnitude;
        QuakeList[NumQuakes].qid =
            atoi(evs[i].event_id[0] == 'E' ? evs[i].event_id + 1
                                           : evs[i].event_id);
        NumQuakes++;
    }
    ewguidb_rows_free(evs);
}

/* --------------------------------------------------------------------
 * USER INTERFACE: MENUS AND EVENTS
 * -------------------------------------------------------------------- */
 /***********************************************************************
  *                     on_events_number_activate()                     *
  *             Shows a dialog to set how many quakes are drawn on      *
  *             the map, then redraws it.                               *
  *               Nothing.                                              *
  ***********************************************************************/

static void on_events_dialog_response(GObject *src, GAsyncResult *res, gpointer data) {
    GtkWidget *spin = data;
    const char *r = adw_message_dialog_choose_finish(ADW_MESSAGE_DIALOG(src), res);
    if (r && !strcmp(r, "ok")) {
        g_max_events_display = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spin));
        if (map_canvas) ewgui_canvas_queue_draw(map_canvas);
    }
    g_object_unref(src);
}

void on_events_number_activate(GtkWidget *widget, gpointer data) {
    (void)widget;
    AdwMessageDialog *dlg = ADW_MESSAGE_DIALOG(adw_message_dialog_new(GTK_WINDOW(data),
                                                   "Events number",
                                                   "Number of events to display:"));
    GtkWidget *spin = gtk_spin_button_new_with_range(1, MAX_QUAKES, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), g_max_events_display);
    adw_message_dialog_set_extra_child(dlg, spin);
    adw_message_dialog_add_response(dlg, "cancel", "_Cancel");
    adw_message_dialog_add_response(dlg, "ok", "_OK");
    adw_message_dialog_set_default_response(dlg, "ok");
    adw_message_dialog_set_close_response(dlg, "cancel");
    adw_message_dialog_choose(dlg, NULL, on_events_dialog_response, spin);
}

 /***********************************************************************
  *                           on_map_scroll()                           *
  *             GTK handler for the mouse wheel: zooms the map in/out   *
  *             keeping the zoom within its limits, and redraws.        *
  *               TRUE (event consumed).                                *
  ***********************************************************************/

static void on_map_scroll(GtkEventControllerScroll *ctrl, double dx, double dy, gpointer data) {
    (void)ctrl; (void)dx; (void)data;
    g_map_zoom = ewgui_geo_zoom_step(g_map_zoom, dy < 0.0, 0.2, 100.0);
    ewgui_canvas_queue_draw(map_canvas);
}

static void on_map_button_press(GtkGestureClick *gesture, int n_press, double x, double y, gpointer data) {
    (void)n_press; (void)data;
    if (gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture)) == 1) {
        g_is_dragging = TRUE;
        g_last_mouse_x = x;
        g_last_mouse_y = y;
    }
}

static void on_map_button_release(GtkGestureClick *gesture, int n_press, double x, double y, gpointer data) {
    (void)n_press; (void)x; (void)y; (void)data;
    if (gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture)) == 1)
        g_is_dragging = FALSE;
}

static void on_map_motion(GtkEventControllerMotion *ctrl, double x, double y, gpointer data) {
    (void)ctrl; (void)data;
    if (g_is_dragging) {
        double dx = x - g_last_mouse_x;
        double dy = y - g_last_mouse_y;
        g_map_pan_x += dx;
        g_map_pan_y += dy;
        g_last_mouse_x = x;
        g_last_mouse_y = y;
        ewgui_canvas_queue_draw(map_canvas);
    }
}

/* --------------------------------------------------------------------
 * WATCHDOG FUNCTION: Refreshes the catalog if the disk file changes
 * -------------------------------------------------------------------- */
 /***********************************************************************
  *                      check_history_file_loop()                      *
  *             Periodic watchdog: reloads the quake history and        *
  *             redraws the map when the history file changes.          *
  *               TRUE always (keeps the timer alive).                  *
  ***********************************************************************/

static gboolean check_history_file_loop(gpointer data) {
    (void)data;

    LoadQuakeHistory();
    if (map_canvas) ewgui_canvas_queue_draw(map_canvas);
    return TRUE;
}

/* --------------------------------------------------------------------
 * MAP CANVAS (Equirectangular Projection + Dynamic Rendering)
 * -------------------------------------------------------------------- */
 /***********************************************************************
  *                            on_draw_map()                            *
  *             Cairo draw handler: renders the base map with the grid, *
  *             the station triangles colored by elevation and the quake*
  *             circles scaled by magnitude, plus the legends.          *
  *               FALSE always.                                         *
  ***********************************************************************/

/* (lat,lon) -> coordenadas de mundo del mapa (se dibuja dentro de la transformación). */
typedef struct { double img_w, img_h; } SnMapCtx;
static void sn_overlay_map(double lat, double lon, void *ud, double *sx, double *sy) {
    SnMapCtx *c = ud;
    ewgui_geo_project(lat, lon, c->img_w, c->img_h, sx, sy);
}

static void on_draw_map(EwGuiCanvas *canvas, cairo_t *cr, int width, int height, void *data) {
    (void)canvas; (void)data;

    if (g_map_pixbuf != NULL) {
        double img_w = gdk_pixbuf_get_width(g_map_pixbuf);
        double img_h = gdk_pixbuf_get_height(g_map_pixbuf);
        
        /* Determine the virtual center of the screen */
        double screen_cx = width / 2.0 + g_map_pan_x;
        double screen_cy = height / 2.0 + g_map_pan_y;

        /* Default focus on Chile if the image is the whole world map (-70.0 Lon, -30.0 Lat) */
        double center_x, center_y;
        ewgui_geo_project(-30.0, -70.0, img_w, img_h, &center_x, &center_y);

        cairo_save(cr);
        
        /* 1. Move the origin to the window center and apply Pan and Global Zoom */
        cairo_translate(cr, screen_cx, screen_cy);
        cairo_scale(cr, g_map_zoom, g_map_zoom);
        cairo_translate(cr, -center_x, -center_y);

        /* 2. Draw Base Image */
        gdk_cairo_set_source_pixbuf(cr, g_map_pixbuf, 0, 0);
        cairo_paint(cr);
        
        /* 3. Draw Grid (Latitude / Longitude) */
        double step = ewgui_geo_grid_step(g_map_zoom);

        cairo_new_path(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.3); /* Semi-transparent white */
        cairo_set_line_width(cr, 1.0 / g_map_zoom);    /* Thickness invariant to zoom */

        for (double lon = -180.0; lon <= 180.0; lon += step) {
            double x; ewgui_geo_project(0.0, lon, img_w, img_h, &x, NULL);
            cairo_move_to(cr, x, 0); cairo_line_to(cr, x, img_h);
        }
        for (double lat = -90.0; lat <= 90.0; lat += step) {
            double y; ewgui_geo_project(lat, 0.0, img_w, img_h, NULL, &y);
            cairo_move_to(cr, 0, y); cairo_line_to(cr, img_w, y);
        }
        cairo_stroke(cr);

        /* 3b. Overlay de líneas (debajo de estaciones y sismos) */
        if (g_overlay != NULL) {
            SnMapCtx octx = { img_w, img_h };
            ewgui_overlay_draw(cr, g_overlay, sn_overlay_map, &octx, 1.0 / g_map_zoom);
        }

        /* 4. Draw Stations with Dynamic Elevation Color */
        cairo_set_line_width(cr, 1.0 / g_map_zoom); 
        
        /* USE OF THE GLOBAL SIZE CONFIGURATION VARIABLE */
        double s_size = g_station_size / g_map_zoom; /* Triangle size adjusted to the zoom */

        for(int i = 0; i < NumEstaciones; i++) {
            if (StaArray[i].lat != 0.0 && StaArray[i].lon != 0.0) {
                double x, y;
                ewgui_geo_project(StaArray[i].lat, StaArray[i].lon, img_w, img_h, &x, &y);

                /* Compute the elevation ratio for the color palette [0.0 = low, 1.0 = high] */
                double elev_ratio = (StaArray[i].elev_m - g_min_elev) / (g_max_elev - g_min_elev);
                if (elev_ratio < 0.0) elev_ratio = 0.0;
                if (elev_ratio > 1.0) elev_ratio = 1.0;

                /* Gradient: Light Green (Low elevation) to Dark Green (High elevation) */
                double r = 0.6 - (0.6 * elev_ratio); 
                double g = 1.0 - (0.7 * elev_ratio); 
                double b = 0.6 - (0.6 * elev_ratio); 

                cairo_new_path(cr); /* Lift the pen, avoids anomalous lines */
                cairo_set_source_rgb(cr, r, g, b);
                cairo_move_to(cr, x, y - s_size);
                cairo_line_to(cr, x - s_size, y + s_size);
                cairo_line_to(cr, x + s_size, y + s_size);
                cairo_close_path(cr);
                cairo_fill_preserve(cr);
                
                cairo_set_source_rgb(cr, 0.0, 0.0, 0.0); /* Black border to distinguish */
                cairo_stroke(cr);
            }
        }

        /* 5. Draw Quakes (Red Circles with Controlled Linear Scaling) */
        int events_to_draw = (NumQuakes > g_max_events_display) ? g_max_events_display : NumQuakes;
        
        for(int i = events_to_draw - 1; i >= 0; i--) { /* We paint from back to front (the newest on top) */
            double x, y;
            ewgui_geo_project(QuakeList[i].lat, QuakeList[i].lon, img_w, img_h, &x, &y);

            double mag = QuakeList[i].mag;
            if (mag < 0.0) mag = 1.0; 
            
            /* Adjusted Linear Scaling: Reduces overlap but keeps obvious differences */
            double radius = (mag * 2.0) / g_map_zoom;

            cairo_new_path(cr); /* Lift the pen between circles */

            if (i == 0) {
                /* Last Event: Bright red (100% Opacity), Thick black border */
                cairo_set_source_rgba(cr, 1.0, 0.0, 0.0, 1.0); 
                cairo_arc(cr, x, y, radius, 0, 2 * M_PI);
                cairo_fill_preserve(cr);
                
                cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 1.0); 
                cairo_set_line_width(cr, 2.0 / g_map_zoom);
                cairo_stroke(cr);
            } else {
                /* Historical Events: Subtle red (50% Opacity), Intermediate dark border */
                cairo_set_source_rgba(cr, 0.9, 0.2, 0.2, 0.50); 
                cairo_arc(cr, x, y, radius, 0, 2 * M_PI);
                cairo_fill_preserve(cr);
                
                cairo_set_source_rgba(cr, 0.4, 0.0, 0.0, 0.6); 
                cairo_set_line_width(cr, 1.0 / g_map_zoom);
                cairo_stroke(cr);
            }
        }

        cairo_restore(cr); /* Restore the matrix to absolute pixels to draw UI (Legends) */
        
        /* --- LEGENDS AND VERTICAL SCALES (FIXED UI) --- */
        cairo_new_path(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.85); /* Expanded semi-transparent box */
        cairo_rectangle(cr, 10, height - 370, 120, 360);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        
        cairo_new_path(cr);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 12.0);
        cairo_move_to(cr, 20, height - 345);
        cairo_show_text(cr, "Magnitude");

        /* Circle Scale for Magnitudes (Vertical Layout) */
        double mag_base_x = 40;
        double mag_base_y = height - 310;
        for (int m = 4; m <= 8; m++) {
            double r = m * 2.0; /* Coherent with the adjusted map multiplier */
            
            cairo_new_path(cr);
            cairo_set_source_rgba(cr, 0.9, 0.2, 0.2, 0.6); 
            cairo_arc(cr, mag_base_x, mag_base_y, r, 0, 2 * M_PI);
            cairo_fill_preserve(cr);
            
            cairo_set_source_rgba(cr, 0.4, 0.0, 0.0, 0.8);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            
            cairo_new_path(cr);
            char m_lbl[8];
            snprintf(m_lbl, sizeof(m_lbl), "M%d", m);
            cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
            cairo_set_font_size(cr, 12.0);
            cairo_move_to(cr, mag_base_x + 25, mag_base_y + 4);
            cairo_show_text(cr, m_lbl);
            
            mag_base_y += 35; /* Readjusted vertical spacing */
        }

        /* Color Scale for Elevation (Green Triangle + Text) */
        double t_x = 25.0;
        double t_y = height - 120.0;
        
        /* FIX: We link the legend triangle to the size of the global parameter */
        double leg_s_size = g_station_size; 

        cairo_new_path(cr);
        cairo_set_source_rgb(cr, 0.0, 0.8, 0.0); /* Representative green */
        cairo_move_to(cr, t_x, t_y - leg_s_size);
        cairo_line_to(cr, t_x - leg_s_size, t_y + leg_s_size);
        cairo_line_to(cr, t_x + leg_s_size, t_y + leg_s_size);
        cairo_close_path(cr);
        cairo_fill_preserve(cr);
        
        cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        cairo_new_path(cr);
        cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_set_font_size(cr, 12.0);
        cairo_move_to(cr, t_x + 12.0, t_y + 4.0);
        cairo_show_text(cr, "Elevation (m)");

        cairo_pattern_t *pat = cairo_pattern_create_linear(0, height - 20, 0, height - 100);
        cairo_pattern_add_color_stop_rgb(pat, 0.0, 0.6, 1.0, 0.6); /* Light Green (Low) */
        cairo_pattern_add_color_stop_rgb(pat, 1.0, 0.0, 0.3, 0.0); /* Dark Green (High) */
        
        cairo_new_path(cr);
        cairo_rectangle(cr, 25, height - 100, 20, 80);
        cairo_set_source(cr, pat);
        cairo_fill(cr);
        cairo_pattern_destroy(pat);
        
        cairo_new_path(cr);
        cairo_rectangle(cr, 25, height - 100, 20, 80);
        cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        /* Round the elevation scale values for visual cleanliness */
        int min_val = (int)(floor(g_min_elev / 100.0) * 100);
        if (min_val < 0 && g_min_elev >= 0.0) min_val = 0; 
        int max_val = (int)(ceil(g_max_elev / 100.0) * 100);

        char min_el[32], max_el[32];
        snprintf(min_el, sizeof(min_el), "%d", min_val);
        snprintf(max_el, sizeof(max_el), "%d", max_val);
        
        cairo_new_path(cr);
        cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_set_font_size(cr, 14.0); /* Larger elevation numbers */
        
        cairo_move_to(cr, 55, height - 20);
        cairo_show_text(cr, min_el);
        
        cairo_move_to(cr, 55, height - 90);
        cairo_show_text(cr, max_el);

    } else {
        /* Fallback: If the JPG file does not exist, draw a gray/bluish background */
        cairo_set_source_rgb(cr, 0.85, 0.92, 0.98); 
        cairo_rectangle(cr, 0, 0, width, height);
        cairo_fill(cr);

        cairo_set_source_rgb(cr, 0.5, 0.5, 0.5);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 14);
        cairo_move_to(cr, width / 2 - 120, height / 2);
        cairo_show_text(cr, "Missing map file (Equirectangular)");
    }

    /* Perimeter frame */
    cairo_new_path(cr);
    cairo_set_source_rgb(cr, 0.3, 0.3, 0.3);
    cairo_set_line_width(cr, 3.0);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_stroke(cr);
}

 /***********************************************************************
  *                               main()                                *
  *             Entry point: reads the config, connects to Earthworm,   *
  *             loads the stations and quake history, builds the GTK    *
  *             interface and runs the main loop.                       *
  *               0 on clean exit.                                      *
  ***********************************************************************/

static void act_events_number(GSimpleAction *action, GVariant *param, gpointer user_data) {
    (void)action; (void)param;
    on_events_number_activate(NULL, user_data);
}

/* Exporta el mapa a SVG/PDF/PNG (diálogo Guardar). */
static void act_export(GSimpleAction *a, GVariant *p, gpointer ud) {
    (void)a; (void)p;
    ewgui_export_dialog_run(map_canvas, GTK_WINDOW(ud));
}

/* Conmutador claro/oscuro (menú del headerbar) vía AdwStyleManager. */
static void on_toggle_dark(GSimpleAction *action, GVariant *param, gpointer user_data) {
    GVariant *st;
    gboolean active;
    (void)param; (void)user_data;
    st = g_action_get_state(G_ACTION(action));
    active = !g_variant_get_boolean(st);
    g_variant_unref(st);
    g_simple_action_set_state(action, g_variant_new_boolean(active));
    adw_style_manager_set_color_scheme(adw_style_manager_get_default(),
        active ? ADW_COLOR_SCHEME_FORCE_DARK : ADW_COLOR_SCHEME_DEFAULT);
}

static void on_overlay_changed(void *ud) {
    size_t i;
    (void)ud;
    if (g_overlay) {
        for (i = 0; i < g_overlay->nlayers; i++) {
            EwOverlayLayer *L = &g_overlay->layers[i];
            logit("et", "  #layer name=%s color=%02X%02X%02X width=%.1f  (copy to overlay file)\n",
                  L->name,
                  (unsigned)(L->color[0] > 0.0 ? (L->color[0] < 1.0 ? L->color[0] * 255.0 + 0.5 : 255.0) : 0.0),
                  (unsigned)(L->color[1] > 0.0 ? (L->color[1] < 1.0 ? L->color[1] * 255.0 + 0.5 : 255.0) : 0.0),
                  (unsigned)(L->color[2] > 0.0 ? (L->color[2] < 1.0 ? L->color[2] * 255.0 + 0.5 : 255.0) : 0.0),
                  L->width);
        }
    }
    if (map_canvas) ewgui_canvas_queue_draw(map_canvas);
}

static void act_overlay_layers(GSimpleAction *a, GVariant *p, gpointer ud) {
    (void)a; (void)p;
    if (!g_overlay || g_overlay->nlayers == 0) return;
    ewgui_overlay_dialog_run(g_overlay, GTK_WINDOW(ud), on_overlay_changed, NULL);
}

static void act_overlay_reload(GSimpleAction *a, GVariant *p, gpointer ud) {
    (void)a; (void)p; (void)ud;
    LoadOverlays();
    if (map_canvas) ewgui_canvas_queue_draw(map_canvas);
}

static void on_activate(GtkApplication *app, gpointer user_data) {
    GtkWidget *vbox_main;
    (void)user_data;

    GtkWidget *window = adw_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Network & Seismicity Viewer");
    gtk_window_set_default_size(GTK_WINDOW(window), 800, 600);

    /* --- Acciones GIO (menú del headerbar) --- */
    GSimpleActionGroup *actions = g_simple_action_group_new();
    ewgui_action_add(G_ACTION_MAP(actions), "events-number", NULL, act_events_number, window);
    GSimpleAction *dark = g_simple_action_new_stateful("dark-mode", NULL,
                                                       g_variant_new_boolean(FALSE));
    g_signal_connect(dark, "activate", G_CALLBACK(on_toggle_dark), NULL);
    g_action_map_add_action(G_ACTION_MAP(actions), G_ACTION(dark));
    ewgui_action_add(G_ACTION_MAP(actions), "export", NULL, act_export, window);
    ewgui_action_add(G_ACTION_MAP(actions), "overlay-layers", NULL, act_overlay_layers, window);
    ewgui_action_add(G_ACTION_MAP(actions), "overlay-reload", NULL, act_overlay_reload, window);
    gtk_widget_insert_action_group(window, "win", G_ACTION_GROUP(actions));
    g_object_unref(actions);

    static const EwMenuItem ctrl_items[] = {
        { "Events number", "win.events-number", NULL, 0, 0, 0 },
    };
    static const EwMenuItem view_items[] = {
        { "Export view...", "win.export", NULL, 0, 0, 0 },
        { "Dark mode", "win.dark-mode", NULL, 0, 0, 0 },
    };
    static const EwMenuItem overlay_items[] = {
        { "Layers...", "win.overlay-layers", NULL, 0, 0, 0 },
        { "Reload", "win.overlay-reload", NULL, 0, 0, 0 },
    };
    static const EwMenuGroup menu_groups[] = {
        { "Control Panel", ctrl_items, 1 },
        { "View", view_items, 2 },
        { "Overlay", overlay_items, 2 },
    };

    GtkWidget *menu_btn = ewgui_menu_button_new(menu_groups, 3);

    GtkWidget *header = adw_header_bar_new();
    adw_header_bar_pack_end(ADW_HEADER_BAR(header), menu_btn);

    GtkWidget *toolbar_view = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    vbox_main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), vbox_main);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), toolbar_view);

    /* --- MAP CANVAS --- */
    map_canvas = ewgui_canvas_new();
    ewgui_canvas_set_draw(map_canvas, on_draw_map, NULL);
    GtkWidget *map_widget = ewgui_canvas_widget(map_canvas);
    gtk_widget_set_size_request(map_widget, -1, -1);
    gtk_widget_set_vexpand(map_widget, TRUE);

    GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect(scroll, "scroll", G_CALLBACK(on_map_scroll), NULL);
    gtk_widget_add_controller(map_widget, scroll);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 1);
    g_signal_connect(click, "pressed", G_CALLBACK(on_map_button_press), NULL);
    g_signal_connect(click, "released", G_CALLBACK(on_map_button_release), NULL);
    gtk_widget_add_controller(map_widget, GTK_EVENT_CONTROLLER(click));
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(on_map_motion), NULL);
    gtk_widget_add_controller(map_widget, motion);

    gtk_box_append(GTK_BOX(vbox_main), map_widget);

    g_timeout_add(2000, check_history_file_loop, NULL);
    g_timeout_add(1000, ew_background_tasks, NULL);

    gtk_window_present(GTK_WINDOW(window));
}

int main(int argc, char *argv[]) {
    /* Modo headless: carga los overlays del .d y reporta capas/polilíneas. */
    if (argc == 3 && strcmp(argv[1], "--check-overlays") == 0) {
        int nl = 0, np = 0;
        size_t i;
        if (ReadConfig(argv[2]) != 0) return 1;
        LoadOverlays();
        if (g_overlay) {
            nl = (int)g_overlay->nlayers;
            for (i = 0; i < g_overlay->nlayers; i++)
                np += (int)g_overlay->layers[i].nlines;
        }
        printf("overlay_layers=%d overlay_polylines=%d\n", nl, np);
        if (g_overlay) {
            for (i = 0; i < g_overlay->nlayers; i++) {
                const EwOverlayLayer *L = &g_overlay->layers[i];
                size_t k, npt = 0;
                for (k = 0; k < L->nlines; k++) npt += L->lines[k].npts;
                printf("layer %s visible=%d color=%02X%02X%02X width=%.1f polylines=%d vertices=%d\n",
                       L->name, L->visible,
                       (int)(L->color[0] * 255.0 + 0.5), (int)(L->color[1] * 255.0 + 0.5),
                       (int)(L->color[2] * 255.0 + 0.5), L->width,
                       (int)L->nlines, (int)npt);
            }
        }
        ewgui_overlay_free(g_overlay);
        g_overlay = NULL;
        return 0;
    }
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <configfile.d>\n", argv[0]);
        exit(1);
    }
    if (ReadConfig(argv[1]) != 0) exit(1);

    /* Base de datos hipocentral: historial de eventos para el mapa. */
    {
        EwGuiDbConfig dbcfg;
        if (ewguidb_config_load(DbEnvFile, &dbcfg) == 0) {
            if (ewguidb_open(&dbcfg, &g_db) != 0) {
                fprintf(stderr, "csnstaevdisp: BD: %s\n",
                        ewguidb_last_error(g_db));
                ewguidb_close(g_db);
                g_db = NULL;
            }
        } else {
            fprintf(stderr, "csnstaevdisp: no se pudo leer %s\n", DbEnvFile);
        }
    }

    setenv("TZ", "GMT", 1);
    tzset();
    logit_init(argv[1], 0, 1024, LogFile);
    MyPid = getpid();

    setlocale(LC_NUMERIC, "C");

    ConnectToEarthworm();
    
    /* 1. Load Stations (Extract Lat/Lon and Elevation limits) */
    LoadStations();
    
    /* 2. Initial Load of the Quake History */
    LoadQuakeHistory();
    
    /* 3. Load the base map image into memory */
    GError *err = NULL;
    g_map_pixbuf = gdk_pixbuf_new_from_file(MapImageFile, &err);
    if (!g_map_pixbuf) {
        printf(">> [WARNING] Could not load %s: %s\n", MapImageFile, err->message);
        g_error_free(err);
    }

    LoadOverlays();

    AdwApplication *app = adw_application_new("cl.csn.csnstaevdisp", G_APPLICATION_NON_UNIQUE);
    g_app = G_APPLICATION(app);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    int status = g_application_run(g_app, 0, NULL);

    tport_detach(&Region);
    if (g_db) ewguidb_close(g_db);
    if (g_map_pixbuf) g_object_unref(g_map_pixbuf);
    ewgui_overlay_free(g_overlay);
    if (StaArray) free(StaArray);
    
    return status;
}
