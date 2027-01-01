package com.uaszonefilter

/**
 * Singleton that wraps the native C core (libuaszonefilter.so).
 * All methods must be called on the main/UI thread — the C globals are
 * not thread-safe.
 */
object NativeBridge {

    init {
        System.loadLibrary("uaszonefilter")
    }

    /** Loads an ED-269 or ED-318 JSON file from [path]. Returns 1 on success, 0 on error. */
    external fun nativeLoadInput(path: String): Int

    /** Applies a circular filter centered at ([lat], [lon]) with [radiusM] metres radius. */
    external fun nativeFilterApply(lat: Double, lon: Double, radiusM: Double)

    /** Writes the current selection to filtered.json in the same directory as the input file.
     *  Returns 1 on success, 0 on error. */
    external fun nativeWriteFilteredFile(): Int

    /** Builds and returns the full Leaflet map HTML for the current dataset. */
    external fun nativeBuildMapHtml(): String

    /** Returns the last error message set by [show_error] in C, or empty string. */
    external fun nativeGetLastError(): String

    /** Clears the active filter (g_filtered = 0); the loaded dataset remains in memory. */
    external fun nativeReset()

    /** Returns 1 if a dataset has been loaded, 0 otherwise. */
    external fun nativeHasData(): Int

    /**
     * Resets all state (filter + dataset pointer) so the next [nativeLoadInput]
     * starts completely fresh.  Call before loading a new file.
     */
    external fun nativeClearAll()

    /**
     * Builds the Leaflet map HTML (with local asset references instead of CDN URLs)
     * and writes it to [path].  Avoids a large JNI string that would crash with
     * national-scale zone files.  Returns 1 on success, 0 on error.
     */
    external fun nativeWriteMapHtml(path: String): Int
}
