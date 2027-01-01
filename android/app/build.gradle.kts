import java.net.URI
import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// Load signing credentials from ~/.gradle/uaszonefilter.properties (outside the repo).
val signingProps = Properties().also { props ->
    val f = File(System.getProperty("user.home"), ".gradle/uaszonefilter.properties")
    if (f.exists()) f.inputStream().use { props.load(it) }
}

android {
    namespace = "com.uaszonefilter"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.uaszonefilter"
        minSdk = 29
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"

        externalNativeBuild {
            cmake {
                cppFlags += ""
            }
        }

        // arm64-v8a for DJI RC Pro 2; x86_64 for the Android Studio emulator.
        // Release builds strip x86_64 to keep the APK small.
        ndk {
            abiFilters += if (gradle.startParameter.taskNames.any { it.contains("Release", ignoreCase = true) })
                listOf("arm64-v8a")
            else
                listOf("arm64-v8a", "x86_64")
        }
    }

    signingConfigs {
        create("release") {
            storeFile     = signingProps["KEYSTORE_FILE"]?.let { file(it) }
            storePassword = signingProps["KEYSTORE_PASSWORD"] as String?
            keyAlias      = signingProps["KEY_ALIAS"]       as String?
            keyPassword   = signingProps["KEY_PASSWORD"]    as String?
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("release")
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    implementation("androidx.appcompat:appcompat:1.6.1")
    implementation("androidx.core:core-ktx:1.12.0")
    implementation("androidx.activity:activity-ktx:1.8.2")
}

// Downloads Leaflet and leaflet-draw into src/main/assets/ at build time so the
// app works offline (no CDN dependency at runtime).  Files are skipped if they
// already exist, so the download runs only once.
val downloadLeaflet by tasks.registering {
    val assetsDir = layout.projectDirectory.dir("src/main/assets").asFile
    val files = mapOf(
        "leaflet.css"               to "https://unpkg.com/leaflet@1.9.4/dist/leaflet.css",
        "leaflet.js"                to "https://unpkg.com/leaflet@1.9.4/dist/leaflet.js",
        "leaflet.draw.css"          to "https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.css",
        "leaflet.draw.js"           to "https://unpkg.com/leaflet-draw@1.0.4/dist/leaflet.draw.js",
        // Spritesheet images referenced by leaflet.draw.css via relative url('images/...')
        "images/spritesheet.png"    to "https://unpkg.com/leaflet-draw@1.0.4/dist/images/spritesheet.png",
        "images/spritesheet-2x.png" to "https://unpkg.com/leaflet-draw@1.0.4/dist/images/spritesheet-2x.png",
        "images/spritesheet.svg"    to "https://unpkg.com/leaflet-draw@1.0.4/dist/images/spritesheet.svg"
    )
    outputs.files(files.keys.map { File(assetsDir, it) })
    doLast {
        assetsDir.mkdirs()
        files.forEach { (name, url) ->
            val dest = File(assetsDir, name)
            if (!dest.exists()) {
                dest.parentFile.mkdirs()
                logger.lifecycle("Downloading $name …")
                URI(url).toURL().openStream().use { it.copyTo(dest.outputStream()) }
            }
        }
    }
}

tasks.named("preBuild") { dependsOn(downloadLeaflet) }
