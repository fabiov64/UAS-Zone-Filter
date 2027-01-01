package com.uaszonefilter

import android.Manifest
import android.app.AlertDialog
import android.content.ContentUris
import android.content.ContentValues
import android.content.Intent
import android.content.pm.PackageManager
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.media.MediaScannerConnection
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Process
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.provider.Settings
import android.view.View
import android.webkit.JavascriptInterface
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.LinearLayout
import android.widget.Toast
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.util.zip.GZIPInputStream

class MainActivity : AppCompatActivity() {

    private lateinit var webView: WebView
    private lateinit var welcomeView: LinearLayout

    private val pickFileLauncher = registerForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri ->
        if (uri != null) loadZoneFile(uri)
    }

    private val requestLocationLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { granted ->
        if (granted) startLocationUpdates()
    }

    private var locationManager: LocationManager? = null
    private var lastLocation: Location? = null

    private val locationListener = LocationListener { location ->
        lastLocation = location
        if (webView.visibility == View.VISIBLE) updateMapLocation(location)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        webView = findViewById(R.id.webView)
        welcomeView = findViewById(R.id.welcomeView)

        setupWebView()

        findViewById<Button>(R.id.openFileButton).setOnClickListener {
            pickFileLauncher.launch(arrayOf("*/*"))
        }

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (webView.visibility == View.VISIBLE) {
                    showCloseDialog()
                } else {
                    isEnabled = false
                    onBackPressedDispatcher.onBackPressed()
                }
            }
        })

        // If a dataset is already in native memory (after a config change that did
        // not restart the process), restore the map without re-reading the file.
        if (NativeBridge.nativeHasData() != 0) {
            showMap()
        }
    }

    override fun onResume() {
        super.onResume()
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION)
            == PackageManager.PERMISSION_GRANTED) {
            startLocationUpdates()
        }
    }

    override fun onPause() {
        super.onPause()
        stopLocationUpdates()
    }

    // -------------------------------------------------------------------------
    // GPS location
    // -------------------------------------------------------------------------

    private fun ensureLocationUpdates() {
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION)
            != PackageManager.PERMISSION_GRANTED) {
            requestLocationLauncher.launch(Manifest.permission.ACCESS_FINE_LOCATION)
        }
        // If already granted, onResume() already started updates.
    }

    private fun startLocationUpdates() {
        val lm = getSystemService(LOCATION_SERVICE) as LocationManager
        locationManager = lm
        for (provider in listOf(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER)) {
            if (lm.isProviderEnabled(provider)) {
                try {
                    lm.requestLocationUpdates(provider, 5_000L, 5f, locationListener)
                    // Seed lastLocation with the best cached fix available.
                    lm.getLastKnownLocation(provider)?.let { loc ->
                        if (lastLocation == null || loc.accuracy < lastLocation!!.accuracy)
                            lastLocation = loc
                    }
                } catch (_: SecurityException) {}
            }
        }
    }

    private fun stopLocationUpdates() {
        locationManager?.removeUpdates(locationListener)
    }

    private fun updateMapLocation(location: Location) {
        val lat = "%.7f".format(location.latitude)
        val lon = "%.7f".format(location.longitude)
        val acc = "%.1f".format(location.accuracy.coerceAtLeast(1f))
        webView.evaluateJavascript("""
            (function(){
                if(typeof map==='undefined'||!map)return;
                var lat=$lat,lon=$lon,acc=$acc;
                if(!window._gpsDot){
                    window._gpsAcc=L.circle([lat,lon],{
                        radius:acc,color:'#136AEC',fillColor:'#136AEC',
                        fillOpacity:0.15,weight:1,interactive:false
                    }).addTo(map);
                    window._gpsDot=L.circleMarker([lat,lon],{
                        radius:8,color:'white',weight:2,
                        fillColor:'#136AEC',fillOpacity:1,interactive:false
                    }).addTo(map);
                }else{
                    window._gpsDot.setLatLng([lat,lon]);
                    window._gpsAcc.setLatLng([lat,lon]).setRadius(acc);
                }
            })();
        """.trimIndent(), null)
    }

    // -------------------------------------------------------------------------
    // WebView setup
    // -------------------------------------------------------------------------

    private fun setupWebView() {
        webView.settings.apply {
            javaScriptEnabled = true
            domStorageEnabled = true
            @Suppress("SetJavaScriptEnabled")
            allowFileAccess = true          // needed to load leaflet.* from cacheDir
            setSupportZoom(true)
            builtInZoomControls = true
            displayZoomControls = false
            useWideViewPort = true
            loadWithOverviewMode = true
        }
        webView.addJavascriptInterface(AndroidBridge(), "AndroidBridge")
        webView.webViewClient = object : WebViewClient() {
            override fun onPageFinished(view: WebView, url: String) {
                // Override uasPost to route through the Android JS interface.
                // Replaces the webkit / chrome.webview branches in the HTML
                // generated by build_map_html().
                injectAndroidBridge()
            }
        }
    }

    private fun injectAndroidBridge() {
        webView.evaluateJavascript(
            """window.uasPost = function(n, p) {
                   if (window.AndroidBridge) {
                       window.AndroidBridge.postMessage(JSON.stringify({ch: n, data: p}));
                   }
               };""",
            null
        )
        // Restore the blue dot immediately after each page load (filter / reset reloads the map).
        lastLocation?.let { updateMapLocation(it) }
    }

    // -------------------------------------------------------------------------
    // File loading
    // -------------------------------------------------------------------------

    private fun loadZoneFile(uri: Uri) {
        // Reset all C state so a previous dataset (including its filter) does
        // not bleed into the new file.
        NativeBridge.nativeClearAll()

        // Detect gzip by the display name reported by the content provider.
        val displayName = contentResolver.query(
            uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null
        )?.use { c -> if (c.moveToFirst()) c.getString(0) else null }
        val isGzip = displayName?.lowercase()?.endsWith(".gz") == true

        val cacheFile = File(cacheDir, "input.json")
        try {
            contentResolver.openInputStream(uri)?.use { raw ->
                // Wrap in GZIPInputStream on the fly — no .gz copy ever lands on disk.
                val source = if (isGzip) GZIPInputStream(raw) else raw
                cacheFile.outputStream().use { source.copyTo(it) }
            }
        } catch (e: IOException) {
            Toast.makeText(
                this, getString(R.string.error_reading_file, e.message), Toast.LENGTH_LONG
            ).show()
            return
        }

        if (NativeBridge.nativeLoadInput(cacheFile.absolutePath) == 0) {
            Toast.makeText(this, NativeBridge.nativeGetLastError(), Toast.LENGTH_LONG).show()
            return
        }

        showMap()
    }

    // -------------------------------------------------------------------------
    // Map rendering
    // -------------------------------------------------------------------------

    private fun showMap() {
        welcomeView.visibility = View.GONE
        webView.visibility = View.VISIBLE

        // Copy Leaflet from assets to cacheDir once so the HTML can reference
        // them as relative paths via a file:// URL.
        copyLeafletToCache()

        // Write the HTML directly to a file in C — avoids passing a 100+ MB
        // string through JNI (which crashes with national-scale zone files).
        val htmlFile = File(cacheDir, "map.html")
        if (NativeBridge.nativeWriteMapHtml(htmlFile.absolutePath) == 0) {
            Toast.makeText(this, "Errore: impossibile generare la mappa", Toast.LENGTH_LONG).show()
            return
        }

        webView.loadUrl(Uri.fromFile(htmlFile).toString())
        ensureLocationUpdates()
    }

    private fun copyLeafletToCache() {
        val leafletFiles = listOf(
            "leaflet.css", "leaflet.js", "leaflet.draw.css", "leaflet.draw.js",
            // Spritesheets referenced by leaflet.draw.css via url('images/...')
            "images/spritesheet.png", "images/spritesheet-2x.png", "images/spritesheet.svg"
        )
        leafletFiles.forEach { name ->
            val dest = File(cacheDir, name)
            if (!dest.exists()) {
                dest.parentFile?.mkdirs()
                assets.open(name).use { it.copyTo(dest.outputStream()) }
            }
        }
    }

    // -------------------------------------------------------------------------
    // JavaScript bridge (called from Leaflet map buttons)
    // -------------------------------------------------------------------------

    inner class AndroidBridge {
        @JavascriptInterface
        fun postMessage(json: String) {
            try {
                val obj  = JSONObject(json)
                val ch   = obj.getString("ch")
                val data = obj.optJSONObject("data") ?: JSONObject()
                runOnUiThread {
                    when (ch) {
                        "filter" -> handleFilter(data)
                        "reset"  -> handleReset()
                        "quit"   -> showCloseDialog()
                    }
                }
            } catch (_: Exception) { /* malformed message — ignore */ }
        }
    }

    private fun handleFilter(data: JSONObject) {
        val lat    = data.optDouble("lat",    0.0)
        val lon    = data.optDouble("lon",    0.0)
        val radius = data.optDouble("radius", 0.0)

        NativeBridge.nativeFilterApply(lat, lon, radius)

        if (NativeBridge.nativeWriteFilteredFile() == 1) {
            val filteredFile = File(cacheDir, "filtered.json")
            if (filteredFile.exists()) saveToDownloads(filteredFile)
        } else {
            Toast.makeText(this, R.string.error_save_file, Toast.LENGTH_SHORT).show()
        }

        // Reload the map: g_filtered is now 1, so build_map_html() returns
        // only the zones inside the circle.
        showMap()
    }

    private fun handleReset() {
        NativeBridge.nativeReset()
        showMap()
    }

    // -------------------------------------------------------------------------
    // Save filtered.json to Downloads via MediaStore (no external apps needed)
    // -------------------------------------------------------------------------

    private fun saveToDownloads(file: File) {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                if (!Environment.isExternalStorageManager()) {
                    // Open system settings to let the user grant MANAGE_EXTERNAL_STORAGE.
                    // The permission is required to overwrite an existing filtered.json
                    // in Downloads without MediaStore creating filtered(1).json.
                    var opened = false
                    try {
                        startActivity(Intent(
                            Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                            Uri.parse("package:$packageName")))
                        opened = true
                    } catch (_: Exception) {
                        try {
                            startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION))
                            opened = true
                        } catch (_: Exception) {}
                    }
                    if (opened) {
                        Toast.makeText(this, getString(R.string.storage_permission_request), Toast.LENGTH_LONG).show()
                        return
                    }
                    // Settings not reachable on this device — fall through to MediaStore.
                }

                if (Environment.isExternalStorageManager()) {
                    // Direct write: always overwrites, no MediaStore name-collision.
                    val dest = File(
                        Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS),
                        "filtered.json"
                    )
                    file.copyTo(dest, overwrite = true)
                    // Notify MediaStore so the file appears in file managers immediately.
                    MediaScannerConnection.scanFile(
                        this, arrayOf(dest.absolutePath), arrayOf("application/json"), null)
                    Toast.makeText(this, getString(R.string.saved_to_downloads), Toast.LENGTH_LONG).show()
                    return
                }
            }

            // Fallback for API 29 (Android 10) or when MANAGE_EXTERNAL_STORAGE is unavailable.
            saveViaMediaStore(file)
        } catch (e: Exception) {
            Toast.makeText(
                this, "${getString(R.string.error_save_file)}: ${e.message}", Toast.LENGTH_LONG
            ).show()
        }
    }

    private fun saveViaMediaStore(file: File) {
        val collection = MediaStore.Downloads.EXTERNAL_CONTENT_URI

        var targetUri: Uri? = contentResolver.query(
            collection,
            arrayOf(MediaStore.Downloads._ID),
            "${MediaStore.Downloads.DISPLAY_NAME} = ?",
            arrayOf(file.name),
            null
        )?.use { cursor ->
            if (cursor.moveToFirst())
                ContentUris.withAppendedId(collection, cursor.getLong(0))
            else null
        }

        if (targetUri == null) {
            val values = ContentValues().apply {
                put(MediaStore.Downloads.DISPLAY_NAME, file.name)
                put(MediaStore.Downloads.MIME_TYPE, "application/json")
                put(MediaStore.Downloads.IS_PENDING, 1)
            }
            targetUri = contentResolver.insert(collection, values)
                ?: throw IOException("MediaStore insert failed")
        } else {
            contentResolver.update(
                targetUri,
                ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 1) },
                null, null
            )
        }

        contentResolver.openOutputStream(targetUri, "wt")?.use { out ->
            file.inputStream().use { it.copyTo(out) }
        }
        contentResolver.update(
            targetUri,
            ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) },
            null, null
        )

        Toast.makeText(this, getString(R.string.saved_to_downloads), Toast.LENGTH_LONG).show()
    }

    // -------------------------------------------------------------------------
    // Close / navigation
    // -------------------------------------------------------------------------

    private fun showCloseDialog() {
        AlertDialog.Builder(this)
            .setMessage(R.string.quit_confirm)
            .setPositiveButton(R.string.quit_new_file) { _, _ ->
                // Full reset: clear C state so the next file loads from scratch.
                NativeBridge.nativeClearAll()
                webView.loadUrl("about:blank")
                webView.visibility = View.GONE
                welcomeView.visibility = View.VISIBLE
            }
            .setNeutralButton(R.string.quit_close_app) { _, _ ->
                // Remove from recents and kill the process completely.
                finishAndRemoveTask()
                Process.killProcess(Process.myPid())
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }
}
