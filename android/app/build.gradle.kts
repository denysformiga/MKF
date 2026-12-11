plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

android {
    namespace = "io.github.denysformiga.mkf"
    compileSdk = 36

    defaultConfig {
        applicationId = "io.github.denysformiga.mkf"
        minSdk = 29
        targetSdk = 36
        // set by the GitHub workflow from the run number and the tag
        versionCode = System.getenv("MKF_VERSION_CODE")?.toIntOrNull() ?: 1
        versionName = System.getenv("MKF_VERSION") ?: "dev"
    }

    // The signing key is in the repository so that every build, local or on
    // GitHub, can update the installed app. It only identifies this app.
    signingConfigs {
        create("release") {
            storeFile = file("../keystore/mkf-release.jks")
            storePassword = "mkf-release"
            keyAlias = "mkf"
            keyPassword = "mkf-release"
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"))
            signingConfig = signingConfigs.getByName("release")
        }
        debug {
            signingConfig = signingConfigs.getByName("release")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    buildFeatures {
        compose = true
    }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2026.02.01"))
    implementation("androidx.activity:activity-compose:1.8.0")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.core:core-ktx:1.10.1")
}
