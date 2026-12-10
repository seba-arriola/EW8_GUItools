#ifndef NLLOC_BRIDGE_H
#define NLLOC_BRIDGE_H

#include <stddef.h>

/* Convierte una Location de NLLoc ya calculada en memoria (`loc_ptr` es
 * `const Location *`, opaco aqui para no exponer GridLib.h a modulos
 * EarthWorm) a un ARC Y2000 canonico con 1 linea por fase P y 1 por fase S,
 * preservando residuales y rescatando SCNL desde `arc_in`.
 * Devuelve la longitud escrita (>0), -2 si NLLoc marco ABORTED/REJECTED,
 * o -1 en error. */
int nlloc_location_to_arc(const void *loc_ptr,
                          const char *arc_in, int in_len,
                          char *arc_out, size_t out_cap);

/* Ejecuta NLLoc(ctl_path) con return_locations=1 y escribe el ARC Y2000
 * canonico en `out_arc_path`. Devuelve 0 en exito, <0 en fallo/rechazo. */
int nlloc_run_and_write_arc(const char *ctl_path,
                            const char *arc_in, int in_len,
                            const char *out_arc_path);

#endif /* NLLOC_BRIDGE_H */
