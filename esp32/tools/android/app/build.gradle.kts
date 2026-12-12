plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "org.trypillia.android"
    compileSdk = 35

    defaultConfig {
        applicationId = "org.trypillia.android"
        // ProxyFileDescriptorCallback, used for seekable file access, needs API 26.
        minSdk = 26
        targetSdk = 35
        versionCode = 1
        versionName = "0.1.0"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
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
    // The FS1 client, built from ../bridge with gomobile.
    implementation(files("libs/trypillia.aar"))
    implementation("com.github.mik3y:usb-serial-for-android:3.8.1")
}
