#ifndef GZIP_H
#define GZIP_H

#include <stddef.h>

/* Self-contained gzip (RFC 1952) / DEFLATE (RFC 1951) decompressor.
 *
 * No external dependency (no zlib): keeps the project self-contained and
 * buildable with MSVC on Windows, where zlib is not available by default.
 * Used so the app can open .json.gz files directly, like the Android build. */

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 if the buffer begins with the gzip magic bytes (1f 8b). */
int gz_is_gzip(const unsigned char *data, size_t n);

/* Decompresses a gzip stream. On success stores a malloc'd, NUL-terminated
 * buffer in *out (the caller must free it), writes the decompressed byte length
 * (excluding the terminator) to *out_len, and returns 1. Returns 0 on any
 * error (and leaves *out untouched). */
int gz_inflate(const unsigned char *src, size_t srclen, char **out, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* GZIP_H */
