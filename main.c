/*
 * UAS Zone Filter — native macOS C port of interactive_uas_filter (app).py
 *
 * Reads an ED-269 UAS-zone JSON file, shows every zone on an interactive
 * Leaflet map in the browser, lets the user draw a circle, and on "Save"
 * writes the zones whose polygon centroid lies within the geodetic radius
 * to filtered.json **in ED-318 format**.
 *
 * Self-contained: only the C standard library + BSD sockets. The native file
 * dialog and browser control reuse macOS `osascript` / `open`, exactly like
 * the Python version.
 *
 * Modes:
 *   (no args / double-clicked)   run the interactive app (file dialog + server)
 *   <input.json>                 run the app on the given file (skip dialog)
 *   --convert <in269> <out318>   headless ED-269 -> ED-318 conversion, then exit
 */

#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <libgen.h>
#include <signal.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define PORT 5000

/* ================= globals (the loaded dataset) ================= */
static char   *g_src = NULL;        /* kept alive: numbers reference it */
static jval   *g_root = NULL;
static jval   *g_features = NULL;   /* array */
static int     g_filtered = 0;
static size_t *g_sel = NULL;        /* selected feature indices when filtered */
static size_t  g_nsel = 0;
static char    g_input_dir[4096] = ".";
static char    g_base_title[900] = "";   /* title from the input, uncropped */

/* ================= small helpers ================= */

static void show_error(const char *msg) {
    /* Surface fatal errors visibly even when launched from Finder.
     * The message is embedded in a single-quoted shell argument, so any
     * apostrophe in it must be escaped as '\'' to avoid breaking the command. */
    char esc[2048];
    size_t j = 0;
    for (size_t i = 0; msg[i] && j + 5 < sizeof esc; i++) {
        if (msg[i] == '\'') {
            if (j + 5 >= sizeof esc) break;
            esc[j++] = '\''; esc[j++] = '\\'; esc[j++] = '\''; esc[j++] = '\'';
        } else {
            esc[j++] = msg[i];
        }
    }
    esc[j] = 0;

    char cmd[4096];
    snprintf(cmd, sizeof cmd,
             "osascript -e 'display dialog \"%s\" buttons {\"OK\"} with icon stop' >/dev/null 2>&1",
             esc);
    system(cmd);
    fprintf(stderr, "%s\n", msg);
}

/* ================= geodesy ================= */

/* Vincenty inverse on the WGS-84 ellipsoid -> distance in metres.
 * Matches pyproj.Geod(ellps="WGS84").inv() to sub-millimetre at these ranges. */
static double geod_dist(double lat1, double lon1, double lat2, double lon2) {
    const double a = 6378137.0, f = 1.0 / 298.257223563, b = a * (1.0 - f);
    double L = (lon2 - lon1) * M_PI / 180.0;
    double U1 = atan((1 - f) * tan(lat1 * M_PI / 180.0));
    double U2 = atan((1 - f) * tan(lat2 * M_PI / 180.0));
    double sinU1 = sin(U1), cosU1 = cos(U1);
    double sinU2 = sin(U2), cosU2 = cos(U2);
    double lambda = L, lambdaP;
    double sinSigma = 0, cosSigma = 0, sigma = 0, cos2Alpha = 0, cos2SigmaM = 0;
    int iter = 0;
    do {
        double sinL = sin(lambda), cosL = cos(lambda);
        sinSigma = sqrt((cosU2 * sinL) * (cosU2 * sinL) +
                        (cosU1 * sinU2 - sinU1 * cosU2 * cosL) *
                        (cosU1 * sinU2 - sinU1 * cosU2 * cosL));
        if (sinSigma == 0) return 0.0;           /* coincident points */
        cosSigma = sinU1 * sinU2 + cosU1 * cosU2 * cosL;
        sigma = atan2(sinSigma, cosSigma);
        double sinAlpha = cosU1 * cosU2 * sinL / sinSigma;
        cos2Alpha = 1 - sinAlpha * sinAlpha;
        cos2SigmaM = (cos2Alpha != 0) ? cosSigma - 2 * sinU1 * sinU2 / cos2Alpha : 0;
        double C = f / 16 * cos2Alpha * (4 + f * (4 - 3 * cos2Alpha));
        lambdaP = lambda;
        lambda = L + (1 - C) * f * sinAlpha *
                 (sigma + C * sinSigma * (cos2SigmaM + C * cosSigma *
                 (-1 + 2 * cos2SigmaM * cos2SigmaM)));
    } while (fabs(lambda - lambdaP) > 1e-12 && ++iter < 200);

    double u2 = cos2Alpha * (a * a - b * b) / (b * b);
    double A = 1 + u2 / 16384 * (4096 + u2 * (-768 + u2 * (320 - 175 * u2)));
    double B = u2 / 1024 * (256 + u2 * (-128 + u2 * (74 - 47 * u2)));
    double deltaSigma = B * sinSigma * (cos2SigmaM + B / 4 *
        (cosSigma * (-1 + 2 * cos2SigmaM * cos2SigmaM) -
         B / 6 * cos2SigmaM * (-3 + 4 * sinSigma * sinSigma) *
         (-3 + 4 * cos2SigmaM * cos2SigmaM)));
    return b * A * (sigma - deltaSigma);
}

/* ================= polygon centroid ================= */

/* Accumulate the signed-area and area-weighted centroid moments of one linear
 * ring (array of [lng,lat] points). */
static void ring_accum(const jval *ring, double *area, double *mx, double *my) {
    size_t n = jarr_len(ring);
    double A = 0, Cx = 0, Cy = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        const jval *p1 = jarr_at(ring, i), *p2 = jarr_at(ring, i + 1);
        double x1 = jnum(jarr_at(p1, 0)), y1 = jnum(jarr_at(p1, 1));
        double x2 = jnum(jarr_at(p2, 0)), y2 = jnum(jarr_at(p2, 1));
        double cross = x1 * y2 - x2 * y1;
        A += cross;
        Cx += (x1 + x2) * cross;
        Cy += (y1 + y2) * cross;
    }
    A *= 0.5;
    *area += A;
    *mx += Cx / 6.0;          /* = (sum of (x1+x2)*cross)/6 = area-weighted x * ... */
    *my += Cy / 6.0;
}

/* Centroid of a GeoJSON geometry (Polygon or MultiPolygon). Returns 1 on
 * success. cx = longitude, cy = latitude; *area = signed area (for weighting). */
static int geom_centroid(const jval *hp, double *cx, double *cy, double *area) {
    const char *type = jstr(jobj_get(hp, "type"));
    const jval *coords = jobj_get(hp, "coordinates");
    if (!type || !coords) return 0;
    double A = 0, Mx = 0, My = 0;
    if (strcmp(type, "Polygon") == 0) {
        for (size_t r = 0; r < jarr_len(coords); r++)
            ring_accum(jarr_at(coords, r), &A, &Mx, &My);
    } else if (strcmp(type, "MultiPolygon") == 0) {
        for (size_t pi = 0; pi < jarr_len(coords); pi++) {
            const jval *poly = jarr_at(coords, pi);
            for (size_t r = 0; r < jarr_len(poly); r++)
                ring_accum(jarr_at(poly, r), &A, &Mx, &My);
        }
    } else {
        return 0;
    }
    if (A == 0) return 0;
    *cx = Mx / A;
    *cy = My / A;
    *area = A;
    return 1;
}

/* ================= colour (matches get_color in the Python) ================= */
static const char *get_color(double lower, const char *vref) {
    if (vref && strcmp(vref, "AGL") == 0 && lower == 0) return "red";
    if (lower == 25) return "orange";
    if (lower == 45) return "yellow";
    if (lower == 60) return "lightblue";
    return "purple";
}

/* ================= iteration over the displayed feature set ================= */
static size_t display_count(void) {
    return g_filtered ? g_nsel : jarr_len(g_features);
}
static jval *display_at(size_t i) {
    size_t idx = g_filtered ? g_sel[i] : i;
    return jarr_at(g_features, idx);
}

/* ================= filter ================= */

static void filter_apply(double lat, double lon, double radius_m) {
    size_t nf = jarr_len(g_features);
    if (!g_sel) g_sel = malloc(nf * sizeof(size_t));
    g_nsel = 0;
    for (size_t i = 0; i < nf; i++) {
        jval *feat = jarr_at(g_features, i);
        jval *geom = jobj_get(feat, "geometry");
        int hit = 0;
        for (size_t v = 0; v < jarr_len(geom) && !hit; v++) {
            jval *hp = jobj_get(jarr_at(geom, v), "horizontalProjection");
            double cx, cy, area;
            if (!geom_centroid(hp, &cx, &cy, &area)) continue;
            if (geod_dist(lat, lon, cy, cx) <= radius_m) hit = 1;
        }
        if (hit) g_sel[g_nsel++] = i;
    }
    g_filtered = 1;
}

/* ================= ED-318 serialization ================= */

static void w_localized(FILE *f, const char *text) {
    fputs("[{\"text\":", f);
    json_write_string(f, text ? text : "", text ? strlen(text) : 0);
    fputs(",\"lang\":\"it-IT\"}]", f);
}

/* Emit a layer limit as a float, matching Python json.dumps(float(x)). */
static void w_float(FILE *f, double v) {
    if (v == floor(v) && fabs(v) < 1e15) fprintf(f, "%.1f", v);
    else {
        char buf[40];
        snprintf(buf, sizeof buf, "%.17g", v);
        fputs(buf, f);
    }
}

/* Lowercased JSON string (for uom: "M" -> "m"). */
static void w_lower_string(FILE *f, const char *s) {
    size_t n = s ? strlen(s) : 0;
    char *tmp = malloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        tmp[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    tmp[n] = 0;
    json_write_string(f, tmp, n);
    free(tmp);
}

/* One ED-269 geometry volume -> ED-318 geometry object with "layer". */
static void w_geom(FILE *f, jval *vol) {
    jval *hp = jobj_get(vol, "horizontalProjection");
    fputs("{\"type\":", f);
    json_write(f, jobj_get(hp, "type"));
    fputs(",\"coordinates\":", f);
    json_write(f, jobj_get(hp, "coordinates"));
    fputs(",\"layer\":{\"upper\":", f);
    w_float(f, jnum(jobj_get(vol, "upperLimit")));
    fputs(",\"upperReference\":", f);
    json_write(f, jobj_get(vol, "upperVerticalReference"));
    fputs(",\"lower\":", f);
    w_float(f, jnum(jobj_get(vol, "lowerLimit")));
    fputs(",\"lowerReference\":", f);
    json_write(f, jobj_get(vol, "lowerVerticalReference"));
    fputs(",\"uom\":", f);
    w_lower_string(f, jstr(jobj_get(vol, "uomDimensions")));
    fputs("}}", f);
}

static void w_feature(FILE *f, jval *feat) {
    jval *geom = jobj_get(feat, "geometry");
    size_t nv = jarr_len(geom);

    fputs("{\"type\":\"Feature\",\"geometry\":", f);
    if (nv == 1) {
        w_geom(f, jarr_at(geom, 0));
    } else {
        fputs("{\"type\":\"GeometryCollection\",\"geometries\":[", f);
        for (size_t i = 0; i < nv; i++) { if (i) fputc(',', f); w_geom(f, jarr_at(geom, i)); }
        fputs("]}", f);
    }

    fputs(",\"properties\":{\"identifier\":", f);
    json_write(f, jobj_get(feat, "identifier"));
    fputs(",\"country\":", f);
    json_write(f, jobj_get(feat, "country"));
    fputs(",\"name\":", f);
    w_localized(f, jstr(jobj_get(feat, "name")));
    fputs(",\"variant\":", f);
    json_write(f, jobj_get(feat, "type"));          /* ED-269 type -> variant */
    fputs(",\"type\":\"CONDITIONAL\"", f);          /* reference maps all restrictions here */
    fputs(",\"reason\":", f);
    {
        jval *r = jobj_get(feat, "reason");
        if (r) json_write(f, r); else fputs("[]", f);
    }

    const char *ori = jstr(jobj_get(feat, "otherReasonInfo"));
    if (ori && *ori) { fputs(",\"otherReasonInfo\":", f); w_localized(f, ori); }

    const char *msg = jstr(jobj_get(feat, "message"));
    if (msg && *msg) { fputs(",\"message\":", f); w_localized(f, msg); }

    jval *za = jobj_get(feat, "zoneAuthority");
    if (za && jarr_len(za) > 0) {
        fputs(",\"zoneAuthority\":[", f);
        for (size_t i = 0; i < jarr_len(za); i++) {
            if (i) fputc(',', f);
            jval *e = jarr_at(za, i);
            fputs("{\"name\":", f);
            w_localized(f, jstr(jobj_get(e, "name")));
            const char *keys[] = { "email", "phone", "purpose" };
            for (int k = 0; k < 3; k++) {
                const char *val = jstr(jobj_get(e, keys[k]));
                if (val && *val) {
                    fprintf(f, ",\"%s\":", keys[k]);
                    json_write_string(f, val, strlen(val));
                }
            }
            fputc('}', f);
        }
        fputc(']', f);
    }

    /* applicability -> limitedApplicability (only time-bounded entries). */
    jval *appl = jobj_get(feat, "applicability");
    int any = 0;
    for (size_t i = 0; i < jarr_len(appl); i++) {
        jval *a = jarr_at(appl, i);
        if (jobj_get(a, "startDateTime") || jobj_get(a, "endDateTime")) { any = 1; break; }
    }
    if (any) {
        fputs(",\"limitedApplicability\":[", f);
        int first = 1;
        for (size_t i = 0; i < jarr_len(appl); i++) {
            jval *a = jarr_at(appl, i);
            jval *s = jobj_get(a, "startDateTime"), *e = jobj_get(a, "endDateTime");
            if (!s && !e) continue;
            if (!first) fputc(',', f);
            first = 0;
            fputs("{\"startDateTime\":", f);
            json_write(f, s);
            fputs(",\"endDateTime\":", f);
            json_write(f, e);
            fputc('}', f);
        }
        fputc(']', f);
    }

    fputs("}}", f);
}

/* Write an ED-318 FeatureCollection. If use_sel, only the selected indices;
 * otherwise every feature. */
static void write_ed318(FILE *f, const char *name, int use_sel) {
    char ts[32];
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &tm);

    fputs("{\"type\":\"FeatureCollection\",\"name\":", f);
    json_write_string(f, name, strlen(name));
    fprintf(f, ",\"metadata\":{\"validFrom\":\"%s\",\"issued\":\"%s\"},\"features\":[", ts, ts);

    size_t n = use_sel ? g_nsel : jarr_len(g_features);
    for (size_t i = 0; i < n; i++) {
        if (i) fputc(',', f);
        size_t idx = use_sel ? g_sel[i] : i;
        w_feature(f, jarr_at(g_features, idx));
    }
    fputs("]}", f);
}

static int write_filtered_file(void) {
    char path[4200];
    snprintf(path, sizeof path, "%s/filtered.json", g_input_dir);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    char name[1024];
    if (g_base_title[0]) snprintf(name, sizeof name, "%s - cropped", g_base_title);
    else snprintf(name, sizeof name, "UAS GeoZones (ED-318)");
    write_ed318(f, name, 1 /* selected */);
    fclose(f);
    return 1;
}

/* ================= map HTML ================= */

typedef struct { jval *geom; double lower; const char *vref; const char *name; const char *color; } zone_t;

static int zone_cmp(const void *a, const void *b) {
    double la = ((const zone_t *)a)->lower, lb = ((const zone_t *)b)->lower;
    if (la < lb) return 1;        /* descending by lower, like the Python sort */
    if (la > lb) return -1;
    return 0;
}

/* Build the interactive map page into a malloc'd string (via open_memstream). */
static char *build_map_html(size_t *out_len) {
    size_t nd = display_count();

    /* collect zones (one per geometry volume) */
    size_t cap = 16, nz = 0;
    zone_t *zs = malloc(cap * sizeof(zone_t));
    double A = 0, Mx = 0, My = 0;   /* area-weighted centroid for the map centre */
    for (size_t i = 0; i < nd; i++) {
        jval *feat = display_at(i);
        const char *name = jstr(jobj_get(feat, "name"));
        jval *geom = jobj_get(feat, "geometry");
        for (size_t v = 0; v < jarr_len(geom); v++) {
            jval *vol = jarr_at(geom, v);
            jval *hp = jobj_get(vol, "horizontalProjection");
            double lower = jnum(jobj_get(vol, "lowerLimit"));
            const char *vref = jstr(jobj_get(vol, "lowerVerticalReference"));
            if (nz == cap) { cap *= 2; zs = realloc(zs, cap * sizeof(zone_t)); }
            zs[nz].geom = hp;
            zs[nz].lower = lower;
            zs[nz].vref = vref ? vref : "";
            zs[nz].name = name ? name : "Unnamed zone";
            zs[nz].color = get_color(lower, vref);
            nz++;
            double cx, cy, ar;
            if (geom_centroid(hp, &cx, &cy, &ar)) { A += ar; Mx += cx * ar; My += cy * ar; }
        }
    }
    qsort(zs, nz, sizeof(zone_t), zone_cmp);

    double clat = 42.0, clon = 12.5;   /* fallback: centre of Italy */
    if (A != 0) { clon = Mx / A; clat = My / A; }

    char *buf = NULL; size_t len = 0;
    FILE *f = open_memstream(&buf, &len);

    fputs(
"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>UAS Map</title>\n"
"<link rel=\"stylesheet\" href=\"https://unpkg.com/leaflet@1.9.4/dist/leaflet.css\"/>\n"
"<link rel=\"stylesheet\" href=\"https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.css\"/>\n"
"<script src=\"https://unpkg.com/leaflet@1.9.4/dist/leaflet.js\"></script>\n"
"<script src=\"https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.js\"></script>\n"
"<style>\n"
"  #map{position:relative;width:100%;height:90vh;}\n"
"  #uasbar{position:absolute;top:10px;left:10px;z-index:9999;display:flex;gap:10px;}\n"
"  .uasbtn{background:white;padding:6px 10px;border:1px solid gray;cursor:pointer;"
"font-weight:bold;white-space:nowrap;}\n"
"  /* push Leaflet's left-side controls (zoom + draw) below the buttons */\n"
"  .leaflet-top.leaflet-left{margin-top:52px;}\n"
"</style></head><body>\n"
"<div id=\"uasbar\">\n"
"<div id=\"save-btn\" class=\"uasbtn\">&#128190; Save</div>\n"
"<div id=\"reset-btn\" class=\"uasbtn\">&#128260; Reset</div>\n"
"<div id=\"quit-btn\" class=\"uasbtn\">&#10060; Quit</div>\n"
"</div>\n"
"<div id=\"map\"></div>\n<script>\n", f);

    fprintf(f, "var map=L.map('map').setView([%.8f,%.8f],7);\n", clat, clon);
    fputs("L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png',"
          "{maxZoom:19,attribution:'&copy; OpenStreetMap'}).addTo(map);\n", f);

    fputs("var zones=[", f);
    for (size_t i = 0; i < nz; i++) {
        if (i) fputc(',', f);
        fputs("{\"geometry\":", f);
        json_write(f, zs[i].geom);
        fprintf(f, ",\"color\":\"%s\",\"lower\":", zs[i].color);
        w_float(f, zs[i].lower);
        fputs(",\"vref\":", f);
        json_write_string(f, zs[i].vref, strlen(zs[i].vref));
        fputs(",\"name\":", f);
        json_write_string(f, zs[i].name, strlen(zs[i].name));
        fputc('}', f);
    }
    fputs("];\n", f);

    fputs(
"zones.forEach(function(z){\n"
"  L.geoJSON(z.geometry,{style:function(){return {color:z.color,fillColor:z.color,weight:2,fillOpacity:0.45};}})\n"
"   .bindTooltip(z.name+' \\u2013 Lower '+z.lower+' '+z.vref).addTo(map);\n"
"});\n"
"var drawn=null;\n"
"map.addControl(new L.Control.Draw({draw:{circle:true,polygon:false,rectangle:false,"
"polyline:false,marker:false,circlemarker:false}}));\n"
"map.on(L.Draw.Event.CREATED,function(e){if(drawn)map.removeLayer(drawn);drawn=e.layer;map.addLayer(drawn);});\n"
"document.getElementById('save-btn').onclick=function(){\n"
"  if(!drawn){alert('Disegna prima un cerchio!');return;}\n"
"  var c=drawn.getLatLng();var r=drawn.getRadius();\n"
"  fetch('/filter',{method:'POST',headers:{'Content-Type':'application/json'},"
"body:JSON.stringify({lat:c.lat,lon:c.lng,radius:r})}).then(function(){window.location.reload();});\n"
"};\n"
"document.getElementById('reset-btn').onclick=function(){fetch('/reset',{method:'POST'}).then(function(){window.location.reload();});};\n"
"document.getElementById('quit-btn').onclick=function(){fetch('/quit',{method:'POST'})"
".finally(function(){try{window.open('','_self');window.close();}catch(e){}});};\n"
"</script></body></html>\n", f);

    fclose(f);
    free(zs);
    if (out_len) *out_len = len;
    return buf;
}

/* ================= HTTP server ================= */

static void send_response(int fd, const char *status, const char *ctype,
                          const char *body, size_t blen) {
    char hdr[512];
    int hn = snprintf(hdr, sizeof hdr,
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        status, ctype, blen);
    ssize_t off = 0;
    while (off < hn) { ssize_t w = write(fd, hdr + off, (size_t)(hn - off)); if (w <= 0) return; off += w; }
    size_t boff = 0;
    while (boff < blen) { ssize_t w = write(fd, body + boff, blen - boff); if (w <= 0) return; boff += (size_t)w; }
}

/* Read a full HTTP request (headers + any Content-Length body). Caller frees. */
static char *read_request(int fd, size_t *body_off) {
    size_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    long content_len = -1;
    size_t header_end = 0;
    for (;;) {
        if (len + 4096 > cap) { cap *= 2; buf = realloc(buf, cap); }
        ssize_t r = read(fd, buf + len, cap - len - 1);
        if (r <= 0) break;
        len += (size_t)r;
        buf[len] = 0;
        if (!header_end) {
            char *p = strstr(buf, "\r\n\r\n");
            if (p) {
                header_end = (size_t)(p - buf) + 4;
                /* case-insensitive-ish search for Content-Length */
                for (char *q = buf; q < p; q++) {
                    if ((q[0] == 'C' || q[0] == 'c') && strncasecmp(q, "Content-Length:", 15) == 0) {
                        content_len = strtol(q + 15, NULL, 10);
                        break;
                    }
                }
            }
        }
        if (header_end) {
            if (content_len < 0) break;                       /* no body */
            if (len >= header_end + (size_t)content_len) break;/* body complete */
        }
    }
    if (body_off) *body_off = header_end;
    return buf;
}

static volatile int g_running = 1;

/* Close the browser tab/window showing our map. We ask each browser (by name,
 * only if it is running) to close the tab whose URL points at our server.
 * Safari and all Chromium-based browsers share this scripting vocabulary.
 * Each browser is a separate osascript call so that an uninstalled one cannot
 * abort the others. This uses Automation permission (prompted once by macOS),
 * which — unlike synthetic keystrokes — does not need Accessibility access. */
static void close_browser_tab(void) {
    static const char *browsers[] = {
        "Safari", "Google Chrome", "Brave Browser", "Microsoft Edge",
        "Chromium", "Vivaldi", "Opera", "Arc"
    };
    for (size_t i = 0; i < sizeof browsers / sizeof browsers[0]; i++) {
        char cmd[2048];
        snprintf(cmd, sizeof cmd,
            "osascript "
            "-e 'if application \"%s\" is running then' "
            "-e 'tell application \"%s\"' "
            "-e 'repeat with w in windows' "
            "-e 'repeat with t in (tabs of w)' "
            "-e 'try' "
            "-e 'if (URL of t) contains \"127.0.0.1:5000\" then close t' "
            "-e 'end try' "
            "-e 'end repeat' "
            "-e 'end repeat' "
            "-e 'end tell' "
            "-e 'end if' "
            ">/dev/null 2>&1",
            browsers[i], browsers[i]);
        system(cmd);
    }
}

static void handle_client(int fd) {
    size_t boff = 0;
    char *req = read_request(fd, &boff);
    if (!req) return;

    char method[8] = "", path[256] = "";
    sscanf(req, "%7s %255s", method, path);

    if (strcmp(method, "GET") == 0 && strcmp(path, "/") == 0) {
        size_t hlen;
        char *html = build_map_html(&hlen);
        send_response(fd, "200 OK", "text/html; charset=utf-8", html, hlen);
        free(html);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/filter") == 0) {
        char err[128];
        jval *body = json_parse(req + boff, strlen(req + boff), err, sizeof err);
        if (body) {
            double lat = jnum(jobj_get(body, "lat"));
            double lon = jnum(jobj_get(body, "lon"));
            double radius = jnum(jobj_get(body, "radius"));
            filter_apply(lat, lon, radius);
            write_filtered_file();
            json_free(body);
        }
        const char *ok = "{\"status\":\"ok\"}";
        send_response(fd, "200 OK", "application/json", ok, strlen(ok));
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/reset") == 0) {
        g_filtered = 0;
        const char *ok = "{\"status\":\"ok\"}";
        send_response(fd, "200 OK", "application/json", ok, strlen(ok));
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/quit") == 0) {
        const char *ok = "{\"status\":\"quitting\"}";
        send_response(fd, "200 OK", "application/json", ok, strlen(ok));
        shutdown(fd, SHUT_WR);
        free(req);
        close(fd);
        /* Close the browser tab/window, then stop the server. */
        close_browser_tab();
        g_running = 0;
        exit(0);
    } else {
        const char *nf = "Not Found";
        send_response(fd, "404 Not Found", "text/plain", nf, strlen(nf));
    }
    free(req);
}

static int run_server(void) {
    signal(SIGPIPE, SIG_IGN);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { show_error("Impossibile creare il socket."); return 1; }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&addr, sizeof addr) < 0) {
        show_error("Porta 5000 occupata. Chiudere l'app che la usa (es. Ricevitore AirPlay) e riprovare.");
        close(s);
        return 1;
    }
    listen(s, 16);

    /* Open the browser once the socket is listening (unless suppressed). */
    if (!getenv("UAS_NO_OPEN"))
        system("open http://127.0.0.1:5000 >/dev/null 2>&1");

    while (g_running) {
        int c = accept(s, NULL, NULL);
        if (c < 0) { if (errno == EINTR) continue; break; }
        handle_client(c);
        close(c);
    }
    close(s);
    return 0;
}

/* ================= macOS file dialog ================= */

static int choose_file(char *out, size_t outsz) {
    FILE *p = popen(
        "osascript -e 'POSIX path of (choose file with prompt \"Seleziona il file ED-269 o ED-318\")' 2>/dev/null",
        "r");
    if (!p) return 0;
    if (!fgets(out, (int)outsz, p)) { pclose(p); return 0; }
    pclose(p);
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
    return n > 0;
}

/* ================= load a dataset ================= */

/* ED-318 stores localized text as [{"text":...,"lang":...}]. Return the J_STR
 * node holding the first "text" (or the value itself if already a string). */
static jval *loc_first(jval *v) {
    if (!v) return NULL;
    if (v->type == J_STR) return v;
    if (v->type == J_ARR && jarr_len(v) > 0) return jobj_get(jarr_at(v, 0), "text");
    return NULL;
}

/* One ED-318 geometry object {type,coordinates,layer} -> an ED-269 volume.
 * Leaf nodes are borrowed from the parsed ED-318 DOM (which stays alive). */
static jval *vol_from_ed318(jval *g) {
    jval *layer = jobj_get(g, "layer");
    jval *hp = json_new_object();
    json_object_set(hp, "type", jobj_get(g, "type"));
    json_object_set(hp, "coordinates", jobj_get(g, "coordinates"));
    jval *vol = json_new_object();
    json_object_set(vol, "horizontalProjection", hp);
    json_object_set(vol, "lowerLimit", jobj_get(layer, "lower"));
    json_object_set(vol, "lowerVerticalReference", jobj_get(layer, "lowerReference"));
    json_object_set(vol, "upperLimit", jobj_get(layer, "upper"));
    json_object_set(vol, "upperVerticalReference", jobj_get(layer, "upperReference"));
    json_object_set(vol, "uomDimensions", jobj_get(layer, "uom"));
    return vol;
}

/* An ED-318 Feature -> an ED-269-shaped feature the rest of the program uses. */
static jval *feature_from_ed318(jval *f) {
    jval *props = jobj_get(f, "properties");
    jval *geom = jobj_get(f, "geometry");
    jval *out = json_new_object();

    jval *v;
    if ((v = jobj_get(props, "identifier"))) json_object_set(out, "identifier", v);
    if ((v = jobj_get(props, "country")))    json_object_set(out, "country", v);
    if ((v = loc_first(jobj_get(props, "name")))) json_object_set(out, "name", v);
    if ((v = jobj_get(props, "variant")))     json_object_set(out, "type", v); /* variant -> type */
    if ((v = jobj_get(props, "reason")))      json_object_set(out, "reason", v);
    if ((v = loc_first(jobj_get(props, "otherReasonInfo")))) json_object_set(out, "otherReasonInfo", v);
    if ((v = loc_first(jobj_get(props, "message"))))         json_object_set(out, "message", v);

    jval *za = jobj_get(props, "zoneAuthority");
    if (za && za->type == J_ARR) {
        jval *zout = json_new_array();
        for (size_t i = 0; i < jarr_len(za); i++) {
            jval *e = jarr_at(za, i), *eo = json_new_object();
            jval *nm = loc_first(jobj_get(e, "name"));
            if (nm) json_object_set(eo, "name", nm);
            for (int k = 0; k < 3; k++) {
                const char *key = (k == 0) ? "email" : (k == 1) ? "phone" : "purpose";
                jval *kv = jobj_get(e, key);
                if (kv) json_object_set(eo, key, kv);
            }
            json_array_push(zout, eo);
        }
        json_object_set(out, "zoneAuthority", zout);
    }

    /* limitedApplicability -> applicability (with startDateTime/endDateTime). */
    jval *aout = json_new_array();
    jval *lim = jobj_get(props, "limitedApplicability");
    if (lim && lim->type == J_ARR) {
        for (size_t i = 0; i < jarr_len(lim); i++) {
            jval *e = jarr_at(lim, i), *ao = json_new_object();
            if ((v = jobj_get(e, "startDateTime"))) json_object_set(ao, "startDateTime", v);
            if ((v = jobj_get(e, "endDateTime")))   json_object_set(ao, "endDateTime", v);
            json_array_push(aout, ao);
        }
    }
    json_object_set(out, "applicability", aout);

    /* geometry: single object or GeometryCollection -> array of volumes. */
    jval *gout = json_new_array();
    if (geom) {
        const char *gt = jstr(jobj_get(geom, "type"));
        if (gt && strcmp(gt, "GeometryCollection") == 0) {
            jval *gs = jobj_get(geom, "geometries");
            for (size_t i = 0; i < jarr_len(gs); i++)
                json_array_push(gout, vol_from_ed318(jarr_at(gs, i)));
        } else {
            json_array_push(gout, vol_from_ed318(geom));
        }
    }
    json_object_set(out, "geometry", gout);
    return out;
}

static int load_input(const char *path) {
    char err[256];
    g_root = json_parse_file(path, &g_src, err, sizeof err);
    if (!g_root) { show_error(err[0] ? err : "Errore di parsing JSON."); return 0; }

    jval *feats = jobj_get(g_root, "features");
    if (!feats || feats->type != J_ARR) {
        show_error("Il file non contiene un array features (formato ED-269 o ED-318 atteso).");
        return 0;
    }

    /* Detect the format: ED-318 is a GeoJSON FeatureCollection whose features
     * carry a "properties" object; ED-269 features have the fields at top level. */
    const char *rtype = jstr(jobj_get(g_root, "type"));
    int is318 = (rtype && strcmp(rtype, "FeatureCollection") == 0);
    if (!is318 && jarr_len(feats) > 0 && jobj_get(jarr_at(feats, 0), "properties"))
        is318 = 1;

    if (is318) {
        jval *arr = json_new_array();
        for (size_t i = 0; i < jarr_len(feats); i++)
            json_array_push(arr, feature_from_ed318(jarr_at(feats, i)));
        g_features = arr;
        const char *nm = jstr(jobj_get(g_root, "name"));
        if (nm) snprintf(g_base_title, sizeof g_base_title, "%s", nm);
    } else {
        g_features = feats;
        const char *title = jstr(jobj_get(g_root, "title"));
        if (title) snprintf(g_base_title, sizeof g_base_title, "%s", title);
    }

    /* input directory for filtered.json */
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", path);
    char *d = dirname(tmp);
    snprintf(g_input_dir, sizeof g_input_dir, "%s", d ? d : ".");
    return 1;
}

/* ================= main ================= */

int main(int argc, char **argv) {
    /* Headless conversion mode: --convert <in269> <out318> */
    if (argc >= 2 && strcmp(argv[1], "--convert") == 0) {
        if (argc < 4) { fprintf(stderr, "usage: %s --convert <in.json> <out.json>\n", argv[0]); return 2; }
        if (!load_input(argv[2])) return 1;
        FILE *f = fopen(argv[3], "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", argv[3]); return 1; }
        const char *name = g_base_title[0] ? g_base_title : "UAS GeoZones (ED-318)";
        write_ed318(f, name, 0 /* all features */);
        fclose(f);
        fprintf(stderr, "wrote %s (%zu features)\n", argv[3], jarr_len(g_features));
        return 0;
    }

    /* Headless filter mode (for parity testing):
     *   --filter <in269> <lat> <lon> <radius_m>
     * prints the selected zone identifiers, one per line. */
    if (argc >= 2 && strcmp(argv[1], "--filter") == 0) {
        if (argc < 6) { fprintf(stderr, "usage: %s --filter <in.json> <lat> <lon> <radius_m>\n", argv[0]); return 2; }
        if (!load_input(argv[2])) return 1;
        filter_apply(atof(argv[3]), atof(argv[4]), atof(argv[5]));
        for (size_t i = 0; i < g_nsel; i++) {
            const char *id = jstr(jobj_get(jarr_at(g_features, g_sel[i]), "identifier"));
            printf("%s\n", id ? id : "");
        }
        return 0;
    }


    /* Determine input file: explicit path arg, else native dialog. */
    char inpath[4096];
    if (argc >= 2 && strncmp(argv[1], "-", 1) != 0) {
        snprintf(inpath, sizeof inpath, "%s", argv[1]);
    } else if (!choose_file(inpath, sizeof inpath)) {
        return 0;   /* user cancelled */
    }

    if (!load_input(inpath)) return 1;
    return run_server();
}
