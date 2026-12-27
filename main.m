/*
 * UAS Zone Filter — native macOS C/ObjC port
 *
 * Reads an ED-269 or ED-318 UAS-zone JSON file, shows every zone on an
 * interactive Leaflet map inside a native macOS window (WKWebView), lets the
 * user draw a circle, and on "Save" writes the filtered zones to filtered.json
 * in ED-318 format.
 *
 * No browser, no HTTP server.  Uses Cocoa + WebKit (macOS 11+).
 *
 * Modes:
 *   (no args / double-clicked)   open file picker, then show the map window
 *   <input.json>                 show the map window on the given file
 *   --convert <in269> <out318>   headless ED-269 -> ED-318 conversion, then exit
 *   --filter  <in> <lat> <lon> <r>  headless filter, prints zone ids, then exit
 */

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <libgen.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ================= globals (the loaded dataset) ================= */
static char   *g_src      = NULL;
static jval   *g_root     = NULL;
static jval   *g_features = NULL;
static int     g_filtered = 0;
static size_t *g_sel      = NULL;
static size_t  g_nsel     = 0;
static char    g_input_dir[4096]  = ".";
static char    g_base_title[900]  = "";

/* ================= small helpers ================= */

static void show_error(const char *msg) {
    char esc[2048];
    size_t j = 0;
    for (size_t i = 0; msg[i] && j + 5 < sizeof esc; i++) {
        if (msg[i] == '\'') {
            esc[j++] = '\''; esc[j++] = '\\'; esc[j++] = '\''; esc[j++] = '\'';
        } else {
            esc[j++] = msg[i];
        }
    }
    esc[j] = 0;
    char cmd[4096];
    snprintf(cmd, sizeof cmd,
             "osascript -e 'display dialog \"%s\" buttons {\"OK\"} with icon stop'"
             " >/dev/null 2>&1", esc);
    system(cmd);
    fprintf(stderr, "%s\n", msg);
}

/* ================= geodesy ================= */

static double geod_dist(double lat1, double lon1, double lat2, double lon2) {
    const double a = 6378137.0, f = 1.0 / 298.257223563, b = a * (1.0 - f);
    double L  = (lon2 - lon1) * M_PI / 180.0;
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
        if (sinSigma == 0) return 0.0;
        cosSigma   = sinU1 * sinU2 + cosU1 * cosU2 * cosL;
        sigma      = atan2(sinSigma, cosSigma);
        double sinAlpha = cosU1 * cosU2 * sinL / sinSigma;
        cos2Alpha  = 1 - sinAlpha * sinAlpha;
        cos2SigmaM = (cos2Alpha != 0) ? cosSigma - 2 * sinU1 * sinU2 / cos2Alpha : 0;
        double C   = f / 16 * cos2Alpha * (4 + f * (4 - 3 * cos2Alpha));
        lambdaP    = lambda;
        lambda     = L + (1 - C) * f * sinAlpha *
                     (sigma + C * sinSigma * (cos2SigmaM + C * cosSigma *
                     (-1 + 2 * cos2SigmaM * cos2SigmaM)));
    } while (fabs(lambda - lambdaP) > 1e-12 && ++iter < 200);

    double u2 = cos2Alpha * (a * a - b * b) / (b * b);
    double A  = 1 + u2 / 16384 * (4096 + u2 * (-768 + u2 * (320 - 175 * u2)));
    double B  = u2 / 1024  * (256  + u2 * (-128 + u2 * (74  - 47  * u2)));
    double deltaSigma = B * sinSigma * (cos2SigmaM + B / 4 *
        (cosSigma * (-1 + 2 * cos2SigmaM * cos2SigmaM) -
         B / 6 * cos2SigmaM * (-3 + 4 * sinSigma * sinSigma) *
         (-3 + 4 * cos2SigmaM * cos2SigmaM)));
    return b * A * (sigma - deltaSigma);
}

/* ================= polygon centroid ================= */

static void ring_accum(const jval *ring, double *area, double *mx, double *my) {
    size_t n = jarr_len(ring);
    double A = 0, Cx = 0, Cy = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        const jval *p1 = jarr_at(ring, i), *p2 = jarr_at(ring, i + 1);
        double x1 = jnum(jarr_at(p1, 0)), y1 = jnum(jarr_at(p1, 1));
        double x2 = jnum(jarr_at(p2, 0)), y2 = jnum(jarr_at(p2, 1));
        double cross = x1 * y2 - x2 * y1;
        A  += cross;
        Cx += (x1 + x2) * cross;
        Cy += (y1 + y2) * cross;
    }
    A  *= 0.5;
    *area += A;
    *mx   += Cx / 6.0;
    *my   += Cy / 6.0;
}

static int geom_centroid(const jval *hp, double *cx, double *cy, double *area) {
    const char *type   = jstr(jobj_get(hp, "type"));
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
    *cx   = Mx / A;
    *cy   = My / A;
    *area = A;
    return 1;
}

/* ================= colour ================= */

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
        int   hit  = 0;
        for (size_t v = 0; v < jarr_len(geom) && !hit; v++) {
            jval *hp = jobj_get(jarr_at(geom, v), "horizontalProjection");
            double cx, cy, ar;
            if (!geom_centroid(hp, &cx, &cy, &ar)) continue;
            if (geod_dist(lat, lon, cy, cx) <= radius_m) hit = 1;
        }
        if (hit) g_sel[g_nsel++] = i;
    }
    g_filtered = 1;
}

/* ================= ED-318 serialization ================= */

static void w_localized(FILE *f, const char *text, const char *lang) {
    fputs("[{\"text\":", f);
    json_write_string(f, text ? text : "", text ? strlen(text) : 0);
    if (lang && *lang) {
        fputs(",\"lang\":", f);
        json_write_string(f, lang, strlen(lang));
    }
    fputs("}]", f);
}

static void w_float(FILE *f, double v) {
    if (v == floor(v) && fabs(v) < 1e15) fprintf(f, "%.1f", v);
    else {
        char buf[40];
        snprintf(buf, sizeof buf, "%.17g", v);
        fputs(buf, f);
    }
}

static void w_lower_string(FILE *f, const char *s) {
    size_t n   = s ? strlen(s) : 0;
    char  *tmp = malloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        tmp[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    tmp[n] = 0;
    json_write_string(f, tmp, n);
    free(tmp);
}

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
    size_t nv  = jarr_len(geom);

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
    w_localized(f, jstr(jobj_get(feat, "name")), jstr(jobj_get(feat, "nameLang")));
    fputs(",\"variant\":", f);
    json_write(f, jobj_get(feat, "type"));
    fputs(",\"type\":", f);
    {
        const char *restr = jstr(jobj_get(feat, "restriction"));
        if (!restr || !*restr) restr = "CONDITIONAL";
        else if (strcmp(restr, "REQ_AUTHORISATION") == 0) restr = "REQ_AUTHORIZATION";
        json_write_string(f, restr, strlen(restr));
    }
    fputs(",\"reason\":", f);
    {
        jval *r = jobj_get(feat, "reason");
        if (r) json_write(f, r); else fputs("[]", f);
    }

    const char *ori = jstr(jobj_get(feat, "otherReasonInfo"));
    if (ori && *ori) { fputs(",\"otherReasonInfo\":", f); w_localized(f, ori, jstr(jobj_get(feat, "otherReasonInfoLang"))); }

    const char *msg = jstr(jobj_get(feat, "message"));
    if (msg && *msg) { fputs(",\"message\":", f); w_localized(f, msg, jstr(jobj_get(feat, "messageLang"))); }

    jval *za = jobj_get(feat, "zoneAuthority");
    if (za && jarr_len(za) > 0) {
        fputs(",\"zoneAuthority\":[", f);
        for (size_t i = 0; i < jarr_len(za); i++) {
            if (i) fputc(',', f);
            jval *e = jarr_at(za, i);
            fputs("{\"name\":", f);
            w_localized(f, jstr(jobj_get(e, "name")), jstr(jobj_get(e, "nameLang")));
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

    jval *appl = jobj_get(feat, "applicability");
    int   any  = 0;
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

static void write_ed318(FILE *f, const char *name, int use_sel) {
    char   ts[32];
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
    write_ed318(f, name, 1);
    fclose(f);
    return 1;
}

/* ================= map HTML (injected into WKWebView) ================= */

typedef struct { jval *geom; double lower; const char *vref; const char *name; const char *color; } zone_t;

static int zone_cmp(const void *a, const void *b) {
    double la = ((const zone_t *)a)->lower, lb = ((const zone_t *)b)->lower;
    if (la < lb) return 1;
    if (la > lb) return -1;
    return 0;
}

static char *build_map_html(size_t *out_len) {
    size_t nd = display_count();

    size_t cap = 16, nz = 0;
    zone_t *zs = malloc(cap * sizeof(zone_t));
    double A = 0, Mx = 0, My = 0;
    for (size_t i = 0; i < nd; i++) {
        jval *feat = display_at(i);
        const char *name = jstr(jobj_get(feat, "name"));
        jval *geom = jobj_get(feat, "geometry");
        for (size_t v = 0; v < jarr_len(geom); v++) {
            jval *vol  = jarr_at(geom, v);
            jval *hp   = jobj_get(vol, "horizontalProjection");
            double lower = jnum(jobj_get(vol, "lowerLimit"));
            const char *vref = jstr(jobj_get(vol, "lowerVerticalReference"));
            if (nz == cap) { cap *= 2; zs = realloc(zs, cap * sizeof(zone_t)); }
            zs[nz].geom  = hp;
            zs[nz].lower = lower;
            zs[nz].vref  = vref ? vref : "";
            zs[nz].name  = name ? name : "Unnamed zone";
            zs[nz].color = get_color(lower, vref);
            nz++;
            double cx, cy, ar;
            if (geom_centroid(hp, &cx, &cy, &ar)) { A += ar; Mx += cx * ar; My += cy * ar; }
        }
    }
    qsort(zs, nz, sizeof(zone_t), zone_cmp);

    double clat = 42.0, clon = 12.5;
    if (A != 0) { clon = Mx / A; clat = My / A; }

    char  *buf = NULL; size_t len = 0;
    FILE  *f   = open_memstream(&buf, &len);

    fputs(
"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>UAS Map</title>\n"
"<link rel=\"stylesheet\" href=\"https://unpkg.com/leaflet@1.9.4/dist/leaflet.css\"/>\n"
"<link rel=\"stylesheet\" href=\"https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.css\"/>\n"
"<script src=\"https://unpkg.com/leaflet@1.9.4/dist/leaflet.js\"></script>\n"
"<script src=\"https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.js\"></script>\n"
"<style>\n"
"  body{margin:0;padding:0;}\n"
"  #map{position:relative;width:100%;height:100vh;}\n"
"  #uasbar{position:absolute;top:10px;left:10px;z-index:9999;display:flex;gap:10px;}\n"
"  .uasbtn{background:white;padding:6px 10px;border:1px solid gray;cursor:pointer;"
"font-weight:bold;white-space:nowrap;border-radius:4px;box-shadow:0 1px 4px rgba(0,0,0,.3);}\n"
"  .uasbtn:hover{background:#f0f0f0;}\n"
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

    /* Render zones then wire up the three native-bridge button handlers. */
    fputs(
/* One shared tooltip — prevents multiple tooltips from stacking on
 * overlapping polygons. A short hide-delay lets mouseover on the next
 * zone cancel the pending removal before it fires. */
"var tip=L.tooltip({opacity:0.9});\n"
"var _th=null;\n"
"zones.forEach(function(z){\n"
"  var lbl=z.name+' \\u2013 Lower '+z.lower+' '+z.vref;\n"
"  L.geoJSON(z.geometry,{style:function(){"
"return{color:z.color,fillColor:z.color,weight:2,fillOpacity:0.45};}})\n"
"   .on('mouseover',function(e){"
"if(_th){clearTimeout(_th);_th=null;}"
"tip.setContent(lbl).setLatLng(e.latlng).addTo(map);})\n"
"   .on('mousemove',function(e){tip.setLatLng(e.latlng);})\n"
"   .on('mouseout', function(){"
"_th=setTimeout(function(){tip.remove();_th=null;},80);})\n"
"   .addTo(map);\n"
"});\n"
"var drawn=null;\n"
"map.addControl(new L.Control.Draw({draw:{circle:true,polygon:false,rectangle:false,"
"polyline:false,marker:false,circlemarker:false}}));\n"
"map.on(L.Draw.Event.CREATED,function(e){"
"if(drawn)map.removeLayer(drawn);drawn=e.layer;map.addLayer(drawn);});\n"

/* Save: send circle parameters to native code via WKScriptMessageHandler */
"document.getElementById('save-btn').onclick=function(){\n"
"  if(!drawn){alert('Please draw a circle first.');return;}\n"
"  var c=drawn.getLatLng();var r=drawn.getRadius();\n"
"  window.webkit.messageHandlers.filter.postMessage({lat:c.lat,lon:c.lng,radius:r});\n"
"};\n"

/* Reset: tell native to clear the filter and reload the map */
"document.getElementById('reset-btn').onclick=function(){\n"
"  window.webkit.messageHandlers.reset.postMessage({});\n"
"};\n"

/* Quit: ask native to terminate the application */
"document.getElementById('quit-btn').onclick=function(){\n"
"  window.webkit.messageHandlers.quit.postMessage({});\n"
"};\n"

"</script></body></html>\n", f);

    fclose(f);
    free(zs);
    if (out_len) *out_len = len;
    return buf;
}

/* ================= load a dataset ================= */

static jval *loc_first(jval *v) {
    if (!v) return NULL;
    if (v->type == J_STR) return v;
    if (v->type == J_ARR && jarr_len(v) > 0) return jobj_get(jarr_at(v, 0), "text");
    return NULL;
}

static jval *loc_lang(jval *v) {
    if (v && v->type == J_ARR && jarr_len(v) > 0) return jobj_get(jarr_at(v, 0), "lang");
    return NULL;
}

static jval *vol_from_ed318(jval *g) {
    jval *layer = jobj_get(g, "layer");
    jval *hp    = json_new_object();
    json_object_set(hp, "type",        jobj_get(g, "type"));
    json_object_set(hp, "coordinates", jobj_get(g, "coordinates"));
    jval *vol = json_new_object();
    json_object_set(vol, "horizontalProjection",   hp);
    json_object_set(vol, "lowerLimit",             jobj_get(layer, "lower"));
    json_object_set(vol, "lowerVerticalReference", jobj_get(layer, "lowerReference"));
    json_object_set(vol, "upperLimit",             jobj_get(layer, "upper"));
    json_object_set(vol, "upperVerticalReference", jobj_get(layer, "upperReference"));
    json_object_set(vol, "uomDimensions",          jobj_get(layer, "uom"));
    return vol;
}

static jval *feature_from_ed318(jval *f) {
    jval *props = jobj_get(f, "properties");
    jval *geom  = jobj_get(f, "geometry");
    jval *out   = json_new_object();
    jval *v, *src;
    if ((v = jobj_get(props, "identifier")))             json_object_set(out, "identifier",     v);
    if ((v = jobj_get(props, "country")))                json_object_set(out, "country",        v);
    src = jobj_get(props, "name");
    if ((v = loc_first(src))) {
        json_object_set(out, "name", v);
        if ((v = loc_lang(src))) json_object_set(out, "nameLang", v);
    }
    if ((v = jobj_get(props, "variant")))                json_object_set(out, "type",           v);
    if ((v = jobj_get(props, "type")))                   json_object_set(out, "restriction",    v);
    if ((v = jobj_get(props, "reason")))                 json_object_set(out, "reason",         v);
    src = jobj_get(props, "otherReasonInfo");
    if ((v = loc_first(src))) {
        json_object_set(out, "otherReasonInfo", v);
        if ((v = loc_lang(src))) json_object_set(out, "otherReasonInfoLang", v);
    }
    src = jobj_get(props, "message");
    if ((v = loc_first(src))) {
        json_object_set(out, "message", v);
        if ((v = loc_lang(src))) json_object_set(out, "messageLang", v);
    }

    jval *za = jobj_get(props, "zoneAuthority");
    if (za && za->type == J_ARR) {
        jval *zout = json_new_array();
        for (size_t i = 0; i < jarr_len(za); i++) {
            jval *e = jarr_at(za, i), *eo = json_new_object();
            jval *nmsrc = jobj_get(e, "name");
            jval *nm = loc_first(nmsrc);
            if (nm) {
                json_object_set(eo, "name", nm);
                jval *lg = loc_lang(nmsrc);
                if (lg) json_object_set(eo, "nameLang", lg);
            }
            for (int k = 0; k < 3; k++) {
                const char *key = (k == 0) ? "email" : (k == 1) ? "phone" : "purpose";
                jval *kv = jobj_get(e, key);
                if (kv) json_object_set(eo, key, kv);
            }
            json_array_push(zout, eo);
        }
        json_object_set(out, "zoneAuthority", zout);
    }

    jval *aout = json_new_array();
    jval *lim  = jobj_get(props, "limitedApplicability");
    if (lim && lim->type == J_ARR) {
        for (size_t i = 0; i < jarr_len(lim); i++) {
            jval *e = jarr_at(lim, i), *ao = json_new_object();
            if ((v = jobj_get(e, "startDateTime"))) json_object_set(ao, "startDateTime", v);
            if ((v = jobj_get(e, "endDateTime")))   json_object_set(ao, "endDateTime",   v);
            json_array_push(aout, ao);
        }
    }
    json_object_set(out, "applicability", aout);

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
    if (!g_root) { show_error(err[0] ? err : "JSON parsing error."); return 0; }

    jval *feats = jobj_get(g_root, "features");
    if (!feats || feats->type != J_ARR) {
        show_error("File does not contain a features array (ED-269 or ED-318 format expected).");
        return 0;
    }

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

    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", path);
    char *d = dirname(tmp);
    snprintf(g_input_dir, sizeof g_input_dir, "%s", d ? d : ".");
    return 1;
}

/* ================================================================
 * Objective-C — WKScriptMessageHandler + AppDelegate
 * ================================================================ */

/* Receives messages posted from the WebView's JavaScript via
 * window.webkit.messageHandlers.<name>.postMessage(...). */
@interface UASScriptHandler : NSObject <WKScriptMessageHandler>
@property (nonatomic, weak) WKWebView *webView;
- (void)reloadMap;
@end

@implementation UASScriptHandler

- (void)userContentController:(WKUserContentController *)ctrl
      didReceiveScriptMessage:(WKScriptMessage *)message
{
    (void)ctrl;
    if ([message.name isEqualToString:@"filter"]) {
        NSDictionary *body = (NSDictionary *)message.body;
        double lat    = [body[@"lat"]    doubleValue];
        double lon    = [body[@"lon"]    doubleValue];
        double radius = [body[@"radius"] doubleValue];
        filter_apply(lat, lon, radius);
        if (!write_filtered_file()) {
            NSAlert *a = [[NSAlert alloc] init];
            a.messageText = @"Error";
            a.informativeText = @"Could not write filtered.json.";
            [a runModal];
        }
        [self reloadMap];
    } else if ([message.name isEqualToString:@"reset"]) {
        g_filtered = 0;
        [self reloadMap];
    } else if ([message.name isEqualToString:@"quit"]) {
        [NSApp terminate:nil];
    }
}

- (void)reloadMap {
    size_t hlen;
    char *html = build_map_html(&hlen);
    NSString *s = [[NSString alloc] initWithBytes:html
                                           length:hlen
                                         encoding:NSUTF8StringEncoding];
    free(html);
    /* Use a data URL as base so that absolute CDN script/link tags load normally. */
    [self.webView loadHTMLString:s baseURL:[NSURL URLWithString:@"about:blank"]];
}

@end


@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (nonatomic, strong) NSWindow        *window;
@property (nonatomic, strong) WKWebView       *webView;
@property (nonatomic, strong) UASScriptHandler *handler;
@end

@implementation AppDelegate

- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;

    char inpath[4096] = "";

    /* Use the first non-flag argument (skip -psn_xxx inserted by Finder). */
    NSArray<NSString *> *args = [[NSProcessInfo processInfo] arguments];
    for (NSUInteger i = 1; i < args.count; i++) {
        if (![args[i] hasPrefix:@"-"]) {
            strlcpy(inpath, args[i].UTF8String, sizeof inpath);
            break;
        }
    }

    /* No path argument: show a native Open panel. */
    if (!inpath[0]) {
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.message  = @"Select an ED-269 or ED-318 file";
        panel.prompt   = @"Open";
        panel.canChooseFiles       = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        panel.allowedFileTypes = @[@"json"];
#pragma clang diagnostic pop
        if ([panel runModal] != NSModalResponseOK || !panel.URL) {
            [NSApp terminate:nil];
            return;
        }
        strlcpy(inpath, panel.URL.fileSystemRepresentation, sizeof inpath);
    }

    if (!load_input(inpath)) {
        [NSApp terminate:nil];
        return;
    }

    [self createWindow];
}

- (void)createWindow
{
    NSRect frame = NSMakeRect(0, 0, 1280, 820);
    NSWindowStyleMask style =
        NSWindowStyleMaskTitled         |
        NSWindowStyleMaskClosable       |
        NSWindowStyleMaskMiniaturizable |
        NSWindowStyleMaskResizable;

    self.window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:style
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    NSString *title = g_base_title[0]
        ? [NSString stringWithUTF8String:g_base_title]
        : @"UAS Zone Filter";
    self.window.title    = title;
    self.window.delegate = self;
    self.window.minSize  = NSMakeSize(640, 480);

    /* Configure the WKWebView with script-message handlers for the three
     * actions the HTML page can trigger. */
    WKWebViewConfiguration *cfg = [[WKWebViewConfiguration alloc] init];
    self.handler = [[UASScriptHandler alloc] init];

    for (NSString *name in @[@"filter", @"reset", @"quit"])
        [cfg.userContentController addScriptMessageHandler:self.handler name:name];

    self.webView = [[WKWebView alloc] initWithFrame:self.window.contentView.bounds
                                      configuration:cfg];
    self.webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.handler.webView = self.webView;

    [self.window.contentView addSubview:self.webView];

    [self.handler reloadMap];

    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
}

/* Close the app when the last (only) window is closed. */
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender
{
    (void)sender;
    return YES;
}

@end

/* ================= main ================= */

int main(int argc, char **argv)
{
    /* Headless conversion mode: --convert <in269> <out318> */
    if (argc >= 2 && strcmp(argv[1], "--convert") == 0) {
        if (argc < 4) { fprintf(stderr, "usage: %s --convert <in.json> <out.json>\n", argv[0]); return 2; }
        if (!load_input(argv[2])) return 1;
        FILE *f = fopen(argv[3], "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", argv[3]); return 1; }
        const char *name = g_base_title[0] ? g_base_title : "UAS GeoZones (ED-318)";
        write_ed318(f, name, 0);
        fclose(f);
        fprintf(stderr, "wrote %s (%zu features)\n", argv[3], jarr_len(g_features));
        return 0;
    }

    /* Headless filter mode: --filter <in269> <lat> <lon> <radius_m> */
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

    /* Interactive GUI mode. */
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppDelegate *delegate = [[AppDelegate alloc] init];
        [app setDelegate:delegate];
        [app activateIgnoringOtherApps:YES];
        [app run];
    }
    return 0;
}
