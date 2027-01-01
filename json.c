#include "json.h"
#ifndef __ANDROID__
#include "gzip.h"
#endif
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

/* MSVC exposes POSIX strdup as _strdup. */
#ifdef _WIN32
#define strdup _strdup
#endif

/* ---- parser ---- */

typedef struct {
    const char *p, *end;
    char *err; size_t errsz;
    jmp_buf jb;
} P;

static void perr(P *ps, const char *m) {
    if (ps->err && ps->errsz) snprintf(ps->err, ps->errsz, "%s", m);
    longjmp(ps->jb, 1);
}

static void *xmalloc(P *ps, size_t n) {
    void *r = malloc(n);
    if (!r) perr(ps, "out of memory");
    return r;
}
static void *xcalloc(P *ps, size_t n, size_t s) {
    void *r = calloc(n, s);
    if (!r) perr(ps, "out of memory");
    return r;
}

static void skipws(P *ps) {
    while (ps->p < ps->end) {
        char c = *ps->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ps->p++;
        else break;
    }
}

static jval *jnew(P *ps, jtype t) {
    jval *v = xcalloc(ps, 1, sizeof(jval));
    v->type = t;
    return v;
}

static void arr_push(P *ps, jval *a, jval *x) {
    if (a->len == a->cap) {
        size_t nc = a->cap ? a->cap * 2 : 8;
        jval **ni = realloc(a->items, nc * sizeof(jval *));
        if (!ni) perr(ps, "out of memory");
        a->items = ni; a->cap = nc;
    }
    a->items[a->len++] = x;
}

static void obj_push(P *ps, jval *o, char *k, jval *x) {
    if (o->olen == o->ocap) {
        size_t nc = o->ocap ? o->ocap * 2 : 8;
        char **nk = realloc(o->keys, nc * sizeof(char *));
        jval **nv = realloc(o->vals, nc * sizeof(jval *));
        if (!nk || !nv) { free(nk); free(nv); perr(ps, "out of memory"); }
        o->keys = nk; o->vals = nv; o->ocap = nc;
    }
    o->keys[o->olen] = k;
    o->vals[o->olen] = x;
    o->olen++;
}

/* Encode one Unicode code point as UTF-8 into buf (<=4 bytes); return count. */
static int utf8_encode(unsigned cp, char *buf) {
    if (cp <= 0x7F) { buf[0] = (char)cp; return 1; }
    if (cp <= 0x7FF) { buf[0] = (char)(0xC0 | (cp >> 6)); buf[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp <= 0xFFFF) { buf[0] = (char)(0xE0 | (cp >> 12)); buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); buf[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
    buf[0] = (char)(0xF0 | (cp >> 18)); buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); buf[3] = (char)(0x80 | (cp & 0x3F)); return 4;
}

static unsigned hex4(P *ps) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        if (ps->p >= ps->end) perr(ps, "bad \\u escape");
        char c = *ps->p++;
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else perr(ps, "bad hex digit");
    }
    return v;
}

/* Parse a string (ps->p is just past the opening quote). Returns owned buffer. */
static char *pstr(P *ps, size_t *outlen) {
    size_t cap = 32, len = 0;
    char *buf = xmalloc(ps, cap);
    for (;;) {
        if (ps->p >= ps->end) perr(ps, "unterminated string");
        unsigned char c = (unsigned char)*ps->p++;
        if (c == '"') break;
        if (c == '\\') {
            if (ps->p >= ps->end) perr(ps, "bad escape");
            char e = *ps->p++;
            char tmp[4]; int tn = 0; char one = 0;
            switch (e) {
                case '"': one = '"'; break;
                case '\\': one = '\\'; break;
                case '/': one = '/'; break;
                case 'b': one = '\b'; break;
                case 'f': one = '\f'; break;
                case 'n': one = '\n'; break;
                case 'r': one = '\r'; break;
                case 't': one = '\t'; break;
                case 'u': {
                    unsigned cp = hex4(ps);
                    if (cp >= 0xD800 && cp <= 0xDBFF) { /* high surrogate */
                        if (ps->p + 1 < ps->end && ps->p[0] == '\\' && ps->p[1] == 'u') {
                            ps->p += 2;
                            unsigned lo = hex4(ps);
                            if (lo >= 0xDC00 && lo <= 0xDFFF)
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                    }
                    tn = utf8_encode(cp, tmp);
                    break;
                }
                default: perr(ps, "bad escape char");
            }
            if (e != 'u') { tmp[0] = one; tn = 1; }
            if (len + (size_t)tn + 1 > cap) { while (len + (size_t)tn + 1 > cap) cap *= 2; buf = realloc(buf, cap); if (!buf) perr(ps, "oom"); }
            memcpy(buf + len, tmp, (size_t)tn); len += (size_t)tn;
        } else {
            if (len + 1 + 1 > cap) { cap *= 2; buf = realloc(buf, cap); if (!buf) perr(ps, "oom"); }
            buf[len++] = (char)c;
        }
    }
    buf[len] = 0;
    if (outlen) *outlen = len;
    return buf;
}

static jval *pval(P *ps);

static jval *parr(P *ps) {
    jval *a = jnew(ps, J_ARR);
    skipws(ps);
    if (ps->p < ps->end && *ps->p == ']') { ps->p++; return a; }
    for (;;) {
        arr_push(ps, a, pval(ps));
        skipws(ps);
        if (ps->p >= ps->end) perr(ps, "unterminated array");
        char c = *ps->p++;
        if (c == ',') { skipws(ps); continue; }
        if (c == ']') break;
        perr(ps, "expected , or ]");
    }
    return a;
}

static jval *pobj(P *ps) {
    jval *o = jnew(ps, J_OBJ);
    skipws(ps);
    if (ps->p < ps->end && *ps->p == '}') { ps->p++; return o; }
    for (;;) {
        skipws(ps);
        if (ps->p >= ps->end || *ps->p != '"') perr(ps, "expected object key");
        ps->p++;
        char *k = pstr(ps, NULL);
        skipws(ps);
        if (ps->p >= ps->end || *ps->p != ':') perr(ps, "expected :");
        ps->p++;
        jval *v = pval(ps);
        obj_push(ps, o, k, v);
        skipws(ps);
        if (ps->p >= ps->end) perr(ps, "unterminated object");
        char c = *ps->p++;
        if (c == ',') continue;
        if (c == '}') break;
        perr(ps, "expected , or }");
    }
    return o;
}

static jval *pnum(P *ps) {
    const char *start = ps->p;
    if (ps->p < ps->end && *ps->p == '-') ps->p++;
    while (ps->p < ps->end) {
        char c = *ps->p;
        if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') ps->p++;
        else break;
    }
    if (ps->p == start) perr(ps, "bad number");
    jval *v = jnew(ps, J_NUM);
    v->nump = start; v->numlen = (size_t)(ps->p - start);
    return v;
}

static jval *pval(P *ps) {
    skipws(ps);
    if (ps->p >= ps->end) perr(ps, "unexpected end");
    char c = *ps->p;
    if (c == '{') { ps->p++; return pobj(ps); }
    if (c == '[') { ps->p++; return parr(ps); }
    if (c == '"') { ps->p++; jval *v = jnew(ps, J_STR); v->str = pstr(ps, &v->slen); return v; }
    if (c == 't') { if (ps->end - ps->p >= 4 && !memcmp(ps->p, "true", 4)) { ps->p += 4; jval *v = jnew(ps, J_BOOL); v->bval = 1; return v; } perr(ps, "bad literal"); }
    if (c == 'f') { if (ps->end - ps->p >= 5 && !memcmp(ps->p, "false", 5)) { ps->p += 5; jval *v = jnew(ps, J_BOOL); v->bval = 0; return v; } perr(ps, "bad literal"); }
    if (c == 'n') { if (ps->end - ps->p >= 4 && !memcmp(ps->p, "null", 4)) { ps->p += 4; return jnew(ps, J_NULL); } perr(ps, "bad literal"); }
    if (c == '-' || (c >= '0' && c <= '9')) return pnum(ps);
    perr(ps, "unexpected character");
    return NULL; /* unreachable */
}

jval *json_parse(const char *text, size_t n, char *errbuf, size_t errsz) {
    P ps;
    ps.p = text; ps.end = text + n; ps.err = errbuf; ps.errsz = errsz;
    if (errbuf && errsz) errbuf[0] = 0;
    /* skip UTF-8 BOM */
    if (n >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        ps.p += 3;
    if (setjmp(ps.jb)) return NULL;
    jval *v = pval(&ps);
    skipws(&ps);
    return v;
}

jval *json_parse_file(const char *path, char **psrc, char *errbuf, size_t errsz) {
    *psrc = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) { if (errbuf) snprintf(errbuf, errsz, "cannot open %s", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); if (errbuf) snprintf(errbuf, errsz, "cannot size file"); return NULL; }
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); if (errbuf) snprintf(errbuf, errsz, "oom"); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;

#ifndef __ANDROID__
    /* Transparently decompress gzip input (.json.gz), like the Android build. */
    if (gz_is_gzip((const unsigned char *)buf, rd)) {
        char  *dec = NULL;
        size_t declen = 0;
        if (!gz_inflate((const unsigned char *)buf, rd, &dec, &declen)) {
            free(buf);
            if (errbuf) snprintf(errbuf, errsz, "cannot decompress %s", path);
            return NULL;
        }
        free(buf);
        buf = dec;
        rd  = declen;
    }
#endif

    jval *v = json_parse(buf, rd, errbuf, errsz);
    if (!v) { free(buf); return NULL; }
    *psrc = buf;
    return v;
}

/* ---- free ---- */
void json_free(jval *v) {
    if (!v) return;
    switch (v->type) {
        case J_STR: free(v->str); break;
        case J_ARR:
            for (size_t i = 0; i < v->len; i++) json_free(v->items[i]);
            free(v->items);
            break;
        case J_OBJ:
            for (size_t i = 0; i < v->olen; i++) { free(v->keys[i]); json_free(v->vals[i]); }
            free(v->keys); free(v->vals);
            break;
        default: break;
    }
    free(v);
}

/* ---- accessors ---- */
jval *jobj_get(const jval *o, const char *key) {
    if (!o || o->type != J_OBJ) return NULL;
    for (size_t i = 0; i < o->olen; i++)
        if (strcmp(o->keys[i], key) == 0) return o->vals[i];
    return NULL;
}
const char *jstr(const jval *v) { return (v && v->type == J_STR) ? v->str : NULL; }
double jnum(const jval *v) {
    if (!v || v->type != J_NUM) return 0;
    char tmp[64];
    size_t n = v->numlen < sizeof(tmp) - 1 ? v->numlen : sizeof(tmp) - 1;
    memcpy(tmp, v->nump, n); tmp[n] = 0;
    return strtod(tmp, NULL);
}
size_t jarr_len(const jval *v) { return (v && v->type == J_ARR) ? v->len : 0; }
jval *jarr_at(const jval *v, size_t i) {
    if (!v || v->type != J_ARR || i >= v->len) return NULL;
    return v->items[i];
}

/* ---- writer ---- */
void json_write_string(FILE *f, const char *s, size_t len) {
    fputc('"', f);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"': fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\b': fputs("\\b", f); break;
            case '\f': fputs("\\f", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            default:
                if (c < 0x20) fprintf(f, "\\u%04x", c);
                else fputc((int)c, f);   /* raw UTF-8 byte */
        }
    }
    fputc('"', f);
}

void json_write(FILE *f, const jval *v) {
    if (!v) { fputs("null", f); return; }
    switch (v->type) {
        case J_NULL: fputs("null", f); break;
        case J_BOOL: fputs(v->bval ? "true" : "false", f); break;
        case J_NUM: fwrite(v->nump, 1, v->numlen, f); break;
        case J_STR: json_write_string(f, v->str, v->slen); break;
        case J_ARR:
            fputc('[', f);
            for (size_t i = 0; i < v->len; i++) { if (i) fputc(',', f); json_write(f, v->items[i]); }
            fputc(']', f);
            break;
        case J_OBJ:
            fputc('{', f);
            for (size_t i = 0; i < v->olen; i++) {
                if (i) fputc(',', f);
                json_write_string(f, v->keys[i], strlen(v->keys[i]));
                fputc(':', f);
                json_write(f, v->vals[i]);
            }
            fputc('}', f);
            break;
    }
}

/* ---- builders ---- */
static void *grow_or_die(void *p, size_t n) {
    void *r = realloc(p, n);
    if (!r) { fprintf(stderr, "out of memory\n"); abort(); }
    return r;
}

jval *json_new_object(void) {
    jval *v = calloc(1, sizeof(jval));
    if (!v) { fprintf(stderr, "out of memory\n"); abort(); }
    v->type = J_OBJ;
    return v;
}

jval *json_new_array(void) {
    jval *v = calloc(1, sizeof(jval));
    if (!v) { fprintf(stderr, "out of memory\n"); abort(); }
    v->type = J_ARR;
    return v;
}

void json_object_set(jval *o, const char *key, jval *v) {
    if (!o || o->type != J_OBJ) return;
    if (o->olen == o->ocap) {
        size_t nc = o->ocap ? o->ocap * 2 : 8;
        o->keys = grow_or_die(o->keys, nc * sizeof(char *));
        o->vals = grow_or_die(o->vals, nc * sizeof(jval *));
        o->ocap = nc;
    }
    o->keys[o->olen] = strdup(key);
    o->vals[o->olen] = v;
    o->olen++;
}

void json_array_push(jval *a, jval *v) {
    if (!a || a->type != J_ARR) return;
    if (a->len == a->cap) {
        size_t nc = a->cap ? a->cap * 2 : 8;
        a->items = grow_or_die(a->items, nc * sizeof(jval *));
        a->cap = nc;
    }
    a->items[a->len++] = v;
}
