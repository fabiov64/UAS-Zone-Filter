#ifndef CORE_H
#define CORE_H

#include <stddef.h>
#include <stdio.h>
#include "json.h"

/* Portable core of UAS Zone Filter.
 *
 * Everything in this module is plain C with no platform UI dependency, so it
 * compiles unchanged on macOS (clang) and Windows (MSVC / clang-cl). The
 * platform front-end (Cocoa on macOS in main.m, Win32 + WebView2 on Windows in
 * main_win.cpp) links against this core and must provide show_error(). */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- shared dataset state (owned by the core) ---- */
extern int     g_filtered;          /* 1 once a filter has been applied */
extern jval   *g_features;          /* normalized feature array (ED-318 shape) */
extern size_t *g_sel;               /* indices of features kept by the filter */
extern size_t  g_nsel;              /* number of entries in g_sel */
extern char    g_base_title[900];   /* dataset title, used for window/file names */

/* ---- provided by the platform front-end ---- */
/* Shows a modal error dialog (and should also log to stderr). */
void  show_error(const char *msg);

/* ---- core operations ---- */
/* Loads an ED-269 or ED-318 JSON file, auto-detecting the format and
 * normalizing features to the ED-318 shape. Returns 1 on success. */
int   load_input(const char *path);

/* Selects the features whose geometry centroid lies within radius_m metres of
 * (lat, lon) and records them in g_sel / g_nsel; sets g_filtered. */
void  filter_apply(double lat, double lon, double radius_m);

/* Writes the current selection to filtered.json in the input directory. */
int   write_filtered_file(void);

/* Serializes the dataset as ED-318 to f. If use_sel is non-zero only the
 * filtered selection is written, otherwise every feature is written. */
void  write_ed318(FILE *f, const char *name, int use_sel);

/* Builds the self-contained Leaflet map HTML for the currently displayed
 * feature set. Returns a malloc'd buffer the caller must free; *out_len
 * receives its byte length. */
char *build_map_html(size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* CORE_H */
