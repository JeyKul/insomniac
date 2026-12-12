import java.time.Instant

// Release builds pass -PinsVersionName=<tag> -PinsVersionCode=<n> (see .github/workflows).
val insVersionName = (project.findProperty("insVersionName") as String?) ?: "0.9.0"
val insVersionCode = (project.findProperty("insVersionCode") as String?)?.toInt() ?: 19

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

android {
    namespace = "dev.nightshot.throughputbench"
    compileSdk = 35
    ndkVersion = "27.0.12077973"

    buildFeatures {
        buildConfig = true
        compose = true
    }

    defaultConfig {
        applicationId = "dev.nightshot.throughputbench"
        minSdk = 24
        targetSdk = 28
        versionCode = insVersionCode
        versionName = insVersionName

        buildConfigField("String", "BUILD_DATE_UTC", "\"${Instant.now()}\"")
        buildConfigField("String", "ANDROID_GRADLE_PLUGIN_VERSION", "\"8.7.3\"")
        buildConfigField("String", "GRADLE_VERSION", "\"8.9\"")
        buildConfigField("String", "KOTLIN_VERSION", "\"2.0.21\"")
        buildConfigField("String", "COMPOSE_BOM_VERSION", "\"2024.12.01\"")
        buildConfigField("int", "COMPILE_SDK", "35")
        buildConfigField("int", "MIN_SDK", "24")
        buildConfigField("int", "TARGET_SDK", "28")
        buildConfigField("int", "JAVA_TARGET", "17")
        buildConfigField("String", "NDK_VERSION", "\"27.0.12077973\"")
        buildConfigField("String", "CMAKE_VERSION", "\"3.22.1\"")

        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }

        externalNativeBuild {
            cmake {
                cppFlags += listOf("-std=c++17", "-DNDEBUG")
                arguments += listOf("-DANDROID_STL=c++_static", "-DINS_ENGINE_VERSION=$insVersionName")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    // Release signing comes from CI secrets; local release builds stay unsigned.
    val keystorePath = System.getenv("INSOMNIAC_KEYSTORE")
    signingConfigs {
        if (keystorePath != null) {
            create("release") {
                storeFile = file(keystorePath)
                storePassword = System.getenv("INSOMNIAC_KEYSTORE_PASSWORD")
                keyAlias = System.getenv("INSOMNIAC_KEY_ALIAS")
                keyPassword = System.getenv("INSOMNIAC_KEY_PASSWORD")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            if (keystorePath != null) signingConfig = signingConfigs.getByName("release")
        }
        debug {
            isMinifyEnabled = false
            // -PinsDevSuffix installs next to a release build (different signing key).
            if (project.hasProperty("insDevSuffix")) {
                applicationIdSuffix = ".dev"
            }
        }
    }

    lint {
        // targetSdk 28 is deliberate: newer targets tighten the app sandbox
        // (SELinux/procfs/sysfs access) that CPU topology discovery relies on.
        disable += "ExpiredTargetSdkVersion"
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2024.12.01"))
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.compose.animation:animation")
    implementation("androidx.compose.material3:material3")
}
