#ifndef JSON_H
#define JSON_H
#include <stddef.h>
#include <stdio.h>

/* Minimal JSON DOM. Number tokens are kept verbatim (as slices into the
 * original source buffer) so that coordinates are re-emitted bit-for-bit.
 * Strings are decoded (escape sequences resolved) into owned UTF-8 buffers. */

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;

typedef struct jval jval;
struct jval {
    jtype type;
    int bval;                              /* J_BOOL */
    const char *nump; size_t numlen;       /* J_NUM: slice into source text */
    char *str; size_t slen;                /* J_STR: decoded, NUL-terminated */
    jval **items; size_t len, cap;         /* J_ARR */
    char **keys; jval **vals; size_t olen, ocap; /* J_OBJ */
};

/* Parse. On error returns NULL and writes a message into errbuf. */
jval *json_parse(const char *text, size_t n, char *errbuf, size_t errsz);
/* Reads a whole file; *psrc receives the malloc'd source buffer which MUST be
 * kept alive as long as the returned DOM is used (numbers reference it). */
jval *json_parse_file(const char *path, char **psrc, char *errbuf, size_t errsz);
void json_free(jval *v);

/* Accessors (all tolerate NULL). */
jval       *jobj_get(const jval *o, const char *key);
const char *jstr(const jval *v);     /* decoded string, or NULL */
double      jnum(const jval *v);     /* numeric value, or 0 */
size_t      jarr_len(const jval *v);
jval       *jarr_at(const jval *v, size_t i);

/* Compact serialization (no spaces), raw UTF-8 (no \\u escaping of non-ASCII),
 * i.e. equivalent to json.dumps(..., ensure_ascii=False, separators=(",",":")). */
void json_write(FILE *f, const jval *v);
void json_write_string(FILE *f, const char *s, size_t len);

/* ---- builders ---- (for assembling a DOM in memory; values are borrowed,
 * i.e. not deep-copied, so the referenced nodes must outlive the container) */
jval *json_new_object(void);
jval *json_new_array(void);
void  json_object_set(jval *o, const char *key, jval *v);  /* key is strdup'd */
void  json_array_push(jval *a, jval *v);

#endif
