/*
 * core.c — portable core of UAS Zone Filter.
 *
 * Geodesy, polygon centroids, the area filter, ED-318 serialization, the
 * Leaflet map HTML generator, and ED-269/ED-318 loading. No platform UI code;
 * the front-end supplies show_error() (see core.h).
 */

#include "core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#ifdef _WIN32
#  include <windows.h>   /* temp-file backing for build_map_html */
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- platform shims ---------------------------------------------------- */

/* Windows CRT has gmtime_s(struct tm*, const time_t*) instead of POSIX
 * gmtime_r(const time_t*, struct tm*). */
#ifdef _WIN32
#  define gmtime_r(t, out) (gmtime_s((out), (t)), (out))
#endif

/* A write-only in-memory stream. On POSIX it is open_memstream(); on Windows,
 * which lacks it, we back it with a temp file and slurp it on finish. */
typedef struct {
    FILE  *f;
    char  *buf;     /* POSIX: filled by open_memstream on close */
    size_t len;
#ifdef _WIN32
    char   path[MAX_PATH];
#endif
} membuf;

static FILE *membuf_open(membuf *m) {
    memset(m, 0, sizeof *m);
#ifdef _WIN32
    char dir[MAX_PATH];
    if (!GetTempPathA(sizeof dir, dir)) strcpy(dir, ".\\");
    if (!GetTempFileNameA(dir, "uas", 0, m->path)) { m->f = NULL; return NULL; }
    m->f = fopen(m->path, "wb+");
#else
    m->f = open_memstream(&m->buf, &m->len);
#endif
    return m->f;
}

static char *membuf_finish(membuf *m, size_t *out_len) {
#ifdef _WIN32
    fflush(m->f);
    fseek(m->f, 0, SEEK_END);
    long sz = ftell(m->f);
    if (sz < 0) sz = 0;
    fseek(m->f, 0, SEEK_SET);
    char *b = malloc((size_t)sz + 1);
    size_t rd = b ? fread(b, 1, (size_t)sz, m->f) : 0;
    if (b) b[rd] = 0;
    fclose(m->f);
    DeleteFileA(m->path);
    if (out_len) *out_len = rd;
    return b;
#else
    fclose(m->f);
    if (out_len) *out_len = m->len;
    return m->buf;
#endif
}

/* Portable dirname: returns the directory part of path into out, handling both
 * '/' and '\\' separators without mutating the input. */
static void path_dirname(const char *path, char *out, size_t outsz) {
    size_t n = path ? strlen(path) : 0;
    while (n > 0 && (path[n - 1] == '/' || path[n - 1] == '\\')) n--;
    size_t cut = 0;
    int    found = 0;
    for (size_t i = 0; i < n; i++)
        if (path[i] == '/' || path[i] == '\\') { cut = i; found = 1; }
    if (!found) { snprintf(out, outsz, "."); return; }
    size_t len = cut ? cut : 1;           /* keep root "/" if that is all there is */
    if (len >= outsz) len = outsz - 1;
    memcpy(out, path, len);
    out[len] = 0;
}

/* ================= globals (the loaded dataset) ================= */
static char   *g_src      = NULL;
static jval   *g_root     = NULL;
jval          *g_features = NULL;
int            g_filtered = 0;
size_t        *g_sel      = NULL;
size_t         g_nsel     = 0;
static char    g_input_dir[4096]  = ".";
char           g_base_title[900]  = "";
static jval   *g_metadata = NULL;   /* original ED-318 header metadata, re-emitted verbatim */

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
    if (strcmp(type, "Point") == 0) {
        if (jarr_len(coords) < 2) return 0;
        *cx = jnum(jarr_at(coords, 0));
        *cy = jnum(jarr_at(coords, 1));
        double r = 0;
        const jval *ext = jobj_get(hp, "extent");
        if (ext) r = jnum(jobj_get(ext, "radius"));
        double rdeg = r / 111320.0;          /* metres -> degrees (approx) */
        *area = M_PI * rdeg * rdeg;
        return 1;
    }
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

/* Case-insensitive ASCII string equality. */
static int ci_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 0;
    }
    return *a == *b;
}

/* Maps a source colour from the ED-318 file (extendedProperties.dflight.color)
 * to a CSS colour Leaflet understands. Known D-Flight Italian names are
 * translated; any other non-empty value is passed through unchanged so hex
 * ("#rrggbb") and English/CSS names also work. Returns NULL when no colour is
 * given, so the caller falls back to the get_color() rules. */
static const char *map_source_color(const char *s) {
    if (!s || !*s) return NULL;
    static const struct { const char *name; const char *css; } tbl[] = {
        { "rosso", "red" },       { "arancione", "orange" }, { "arancio", "orange" },
        { "giallo", "yellow" },   { "verde", "green" },      { "azzurro", "lightblue" },
        { "celeste", "lightblue" },{ "blu", "blue" },        { "viola", "purple" },
        { "rosa", "pink" },       { "grigio", "gray" },      { "nero", "black" },
        { "bianco", "white" },    { "marrone", "brown" },
    };
    for (size_t i = 0; i < sizeof tbl / sizeof tbl[0]; i++)
        if (ci_eq(s, tbl[i].name)) return tbl[i].css;
    return s;   /* already a CSS colour (hex or English name) */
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

void filter_apply(double lat, double lon, double radius_m) {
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
    jval *ext = jobj_get(hp, "extent");
    if (ext) { fputs(",\"extent\":", f); json_write(f, ext); }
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
            fputc('{', f);
            int firstk = 1;
            const char *nm = jstr(jobj_get(e, "name"));
            if (nm && *nm) {
                fputs("\"name\":", f);
                w_localized(f, nm, jstr(jobj_get(e, "nameLang")));
                firstk = 0;
            }
            const char *keys[] = { "email", "phone", "purpose", "siteURL" };
            for (int k = 0; k < 4; k++) {
                const char *val = jstr(jobj_get(e, keys[k]));
                if (val && *val) {
                    if (!firstk) fputc(',', f);
                    firstk = 0;
                    fprintf(f, "\"%s\":", keys[k]);
                    json_write_string(f, val, strlen(val));
                }
            }
            jval *svc = jobj_get(e, "service");
            if (svc) {
                if (!firstk) fputc(',', f);
                firstk = 0;
                fputs("\"service\":", f);
                json_write(f, svc);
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
    jval *ds = jobj_get(feat, "dataSource");
    if (ds) { fputs(",\"dataSource\":", f); json_write(f, ds); }
    jval *ep = jobj_get(feat, "extendedProperties");
    if (ep) { fputs(",\"extendedProperties\":", f); json_write(f, ep); }
    fputs("}}", f);
}

void write_ed318(FILE *f, const char *name, int use_sel) {
    char   ts[32];
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &tm);

    fputs("{\"type\":\"FeatureCollection\",\"name\":", f);
    json_write_string(f, name, strlen(name));
    if (g_metadata) {
        fputs(",\"metadata\":", f);
        json_write(f, g_metadata);
    } else {
        fprintf(f, ",\"metadata\":{\"validFrom\":\"%s\",\"issued\":\"%s\"}", ts, ts);
    }
    fputs(",\"features\":[", f);

    size_t n = use_sel ? g_nsel : jarr_len(g_features);
    for (size_t i = 0; i < n; i++) {
        if (i) fputc(',', f);
        size_t idx = use_sel ? g_sel[i] : i;
        w_feature(f, jarr_at(g_features, idx));
    }
    fputs("]}", f);
}

int write_filtered_file(void) {
    char path[4200];
    snprintf(path, sizeof path, "%s/filtered.json", g_input_dir);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    char name[1024];
    if (g_base_title[0]) snprintf(name, sizeof name, "%s - filtered", g_base_title);
    else snprintf(name, sizeof name, "UAS GeoZones (ED-318)");
    write_ed318(f, name, 1);
    fclose(f);
    return 1;
}

/* ================= map HTML ================= */

typedef struct { jval *geom; double lower; const char *vref; const char *name; const char *color; double radius; } zone_t;

static int zone_cmp(const void *a, const void *b) {
    double la = ((const zone_t *)a)->lower, lb = ((const zone_t *)b)->lower;
    if (la < lb) return 1;
    if (la > lb) return -1;
    return 0;
}

char *build_map_html(size_t *out_len) {
    size_t nd = display_count();

    size_t cap = 16, nz = 0;
    zone_t *zs = malloc(cap * sizeof(zone_t));
    double A = 0, Mx = 0, My = 0;
    for (size_t i = 0; i < nd; i++) {
        jval *feat = display_at(i);
        const char *name = jstr(jobj_get(feat, "name"));
        jval *ep  = jobj_get(feat, "extendedProperties");
        jval *dfl = ep ? jobj_get(ep, "dflight") : NULL;
        const char *srccol = map_source_color(jstr(jobj_get(dfl, "color")));
        jval *geom = jobj_get(feat, "geometry");
        for (size_t v = 0; v < jarr_len(geom); v++) {
            jval *vol  = jarr_at(geom, v);
            jval *hp   = jobj_get(vol, "horizontalProjection");
            double lower = jnum(jobj_get(vol, "lowerLimit"));
            const char *vref = jstr(jobj_get(vol, "lowerVerticalReference"));
            if (nz == cap) { cap *= 2; zs = realloc(zs, cap * sizeof(zone_t)); }
            double radius = 0;
            jval *ext = jobj_get(hp, "extent");
            if (ext) {
                const char *st = jstr(jobj_get(ext, "subType"));
                if (st && strcmp(st, "Circle") == 0) radius = jnum(jobj_get(ext, "radius"));
            }
            zs[nz].geom  = hp;
            zs[nz].lower = lower;
            zs[nz].vref  = vref ? vref : "";
            zs[nz].name  = name ? name : "Unnamed zone";
            zs[nz].color = srccol ? srccol : get_color(lower, vref);
            zs[nz].radius = radius;
            nz++;
            double cx, cy, ar;
            if (geom_centroid(hp, &cx, &cy, &ar)) { A += ar; Mx += cx * ar; My += cy * ar; }
        }
    }
    qsort(zs, nz, sizeof(zone_t), zone_cmp);

    double clat = 42.0, clon = 12.5;
    if (A != 0) { clon = Mx / A; clat = My / A; }

    membuf mb;
    FILE  *f = membuf_open(&mb);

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
"font-family:Arial,sans-serif;font-weight:bold;white-space:nowrap;border-radius:4px;box-shadow:0 1px 4px rgba(0,0,0,.3);}\n"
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
        fputs(",\"radius\":", f);
        w_float(f, zs[i].radius);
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
"  var sty={color:z.color,fillColor:z.color,weight:2,fillOpacity:0.45};\n"
"  var layer;\n"
"  if(z.radius>0&&z.geometry.type==='Point'){\n"
"    var c=z.geometry.coordinates;\n"
"    layer=L.circle([c[1],c[0]],Object.assign({radius:z.radius},sty));\n"
"  } else {\n"
"    layer=L.geoJSON(z.geometry,{style:function(){return sty;}});\n"
"  }\n"
"  layer.on('mouseover',function(e){"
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

/* Native bridge: WKScriptMessageHandler on macOS, chrome.webview on Windows
 * (WebView2). uasPost picks whichever is present. */
"function uasPost(n,p){\n"
"  if(window.webkit&&window.webkit.messageHandlers){"
"window.webkit.messageHandlers[n].postMessage(p);}\n"
"  else if(window.chrome&&window.chrome.webview){"
"window.chrome.webview.postMessage(JSON.stringify({ch:n,data:p}));}\n"
"}\n"

/* Save: send circle parameters to native code */
"document.getElementById('save-btn').onclick=function(){\n"
"  if(!drawn){alert('Please draw a circle first.');return;}\n"
"  var c=drawn.getLatLng();var r=drawn.getRadius();\n"
"  uasPost('filter',{lat:c.lat,lon:c.lng,radius:r});\n"
"};\n"

/* Reset: tell native to clear the filter and reload the map */
"document.getElementById('reset-btn').onclick=function(){\n"
"  uasPost('reset',{});\n"
"};\n"

/* Quit: ask native to terminate the application */
"document.getElementById('quit-btn').onclick=function(){\n"
"  uasPost('quit',{});\n"
"};\n"

"</script></body></html>\n", f);

    free(zs);
    size_t len;
    char *buf = membuf_finish(&mb, &len);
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
    jval *ext = jobj_get(g, "extent");   /* ED-318 Circle: Point + {subType,radius} */
    if (ext) json_object_set(hp, "extent", ext);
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

    /* ED-318 additions absent from ED-269: kept verbatim and re-emitted as-is. */
    if ((v = jobj_get(props, "dataSource")))         json_object_set(out, "dataSource",         v);
    if ((v = jobj_get(props, "extendedProperties"))) json_object_set(out, "extendedProperties", v);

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
            static const char *zkeys[] = { "email", "phone", "purpose", "siteURL" };
            for (int k = 0; k < 4; k++) {
                jval *kv = jobj_get(e, zkeys[k]);
                if (kv) json_object_set(eo, zkeys[k], kv);
            }
            jval *svc = jobj_get(e, "service");   /* ED-318: localized service text */
            if (svc) json_object_set(eo, "service", svc);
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

int load_input(const char *path) {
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

    g_metadata = NULL;
    if (is318) {
        jval *arr = json_new_array();
        for (size_t i = 0; i < jarr_len(feats); i++)
            json_array_push(arr, feature_from_ed318(jarr_at(feats, i)));
        g_features = arr;
        const char *nm = jstr(jobj_get(g_root, "name"));
        if (nm) snprintf(g_base_title, sizeof g_base_title, "%s", nm);
        g_metadata = jobj_get(g_root, "metadata");   /* keep original header verbatim */
    } else {
        g_features = feats;
        const char *title = jstr(jobj_get(g_root, "title"));
        if (title) snprintf(g_base_title, sizeof g_base_title, "%s", title);
    }

    path_dirname(path, g_input_dir, sizeof g_input_dir);
    return 1;
}
