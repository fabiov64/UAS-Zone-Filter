/*
 * native_bridge.c — JNI front-end for UAS Zone Filter (Android).
 *
 * Provides show_error() (required by core.c) and exposes the core API to
 * Kotlin via standard JNI.  All functions are called on the main/UI thread,
 * so there is no locking around the global C state.
 */

#include <jni.h>
#include <string.h>
#include <stdlib.h>
#include <android/log.h>

#include "core.h"

#define LOG_TAG "UASZoneFilter"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

static char g_last_error[512] = "";

/* ---- required by core.c ---- */
void show_error(const char *msg) {
    strncpy(g_last_error, msg ? msg : "", sizeof(g_last_error) - 1);
    g_last_error[sizeof(g_last_error) - 1] = '\0';
    LOGE("%s", g_last_error);
}

/* ---- JNI bindings ---- */

JNIEXPORT jint JNICALL
Java_com_uaszonefilter_NativeBridge_nativeLoadInput(JNIEnv *env, jobject thiz, jstring path) {
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    int result = load_input(p);
    (*env)->ReleaseStringUTFChars(env, path, p);
    return result;
}

JNIEXPORT void JNICALL
Java_com_uaszonefilter_NativeBridge_nativeFilterApply(JNIEnv *env, jobject thiz,
                                                      jdouble lat, jdouble lon,
                                                      jdouble radius_m) {
    (void)env; (void)thiz;
    filter_apply(lat, lon, radius_m);
}

JNIEXPORT jint JNICALL
Java_com_uaszonefilter_NativeBridge_nativeWriteFilteredFile(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    return write_filtered_file();
}

JNIEXPORT jstring JNICALL
Java_com_uaszonefilter_NativeBridge_nativeBuildMapHtml(JNIEnv *env, jobject thiz) {
    (void)thiz;
    size_t len;
    char *html = build_map_html(&len);
    if (!html) return (*env)->NewStringUTF(env, "");
    jstring result = (*env)->NewStringUTF(env, html);
    free(html);
    return result;
}

JNIEXPORT jstring JNICALL
Java_com_uaszonefilter_NativeBridge_nativeGetLastError(JNIEnv *env, jobject thiz) {
    (void)thiz;
    return (*env)->NewStringUTF(env, g_last_error);
}

JNIEXPORT void JNICALL
Java_com_uaszonefilter_NativeBridge_nativeReset(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    g_filtered = 0;
    g_nsel = 0;
    /* g_sel is kept allocated for reuse on the next filter_apply call */
}

JNIEXPORT jint JNICALL
Java_com_uaszonefilter_NativeBridge_nativeHasData(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    return (g_features != NULL) ? 1 : 0;
}

/* Resets all filter state and frees g_sel so the next load_input() starts
 * with a completely clean slate.  g_root/g_src/g_features are left for
 * load_input() to overwrite (freeing them would require modifying core.c). */
JNIEXPORT void JNICALL
Java_com_uaszonefilter_NativeBridge_nativeClearAll(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    g_filtered = 0;
    g_nsel     = 0;
    if (g_sel) { free(g_sel); g_sel = NULL; }
    g_features = NULL;
    g_base_title[0] = '\0';
}

/* Replace all occurrences of `from` with `to` in `src` (malloc'd buffer).
 * Frees `src` and returns a new buffer.  Returns NULL on alloc failure. */
static char *replace_all(char *src, const char *from, const char *to) {
    if (!src) return NULL;
    size_t slen = strlen(src), flen = strlen(from), tlen = strlen(to);
    size_t count = 0;
    for (const char *p = src; (p = strstr(p, from)) != NULL; p += flen) count++;
    if (!count) return src;
    /* newlen is always >= 0: for our CDN→filename substitutions tlen < flen */
    size_t newlen = slen + count * tlen - count * flen;
    char *out = malloc(newlen + 1);
    if (!out) { free(src); return NULL; }
    char *d = out;
    for (const char *p = src;;) {
        const char *f = strstr(p, from);
        if (!f) { strcpy(d, p); break; }
        size_t chunk = (size_t)(f - p);
        memcpy(d, p, chunk); d += chunk;
        memcpy(d, to, tlen); d += tlen;
        p = f + flen;
    }
    free(src);
    return out;
}

/* Builds the Leaflet map HTML with CDN URLs replaced by local filenames,
 * then writes it directly to `path` — avoids returning a large JNI string
 * which would crash on national-scale zone files (100+ MB HTML). */
JNIEXPORT jint JNICALL
Java_com_uaszonefilter_NativeBridge_nativeWriteMapHtml(JNIEnv *env, jobject thiz,
                                                        jstring jpath) {
    (void)thiz;
    size_t len;
    char *html = build_map_html(&len);
    if (!html) return 0;

    html = replace_all(html,
        "https://unpkg.com/leaflet@1.9.4/dist/leaflet.css",           "leaflet.css");
    html = replace_all(html,
        "https://unpkg.com/leaflet@1.9.4/dist/leaflet.js",            "leaflet.js");
    html = replace_all(html,
        "https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.css", "leaflet.draw.css");
    html = replace_all(html,
        "https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.js",  "leaflet.draw.js");
    if (!html) return 0;

    const char *path = (*env)->GetStringUTFChars(env, jpath, NULL);
    FILE *f = fopen(path, "wb");
    int ok = 0;
    if (f) {
        size_t total = strlen(html);
        ok = (fwrite(html, 1, total, f) == total) ? 1 : 0;
        fclose(f);
    }
    (*env)->ReleaseStringUTFChars(env, jpath, path);
    free(html);
    return ok;
}
