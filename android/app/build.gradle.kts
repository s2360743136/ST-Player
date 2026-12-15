import java.util.Properties

plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.compose)
    alias(libs.plugins.kotlin.serialization)
}

// 发布用的签名：密钥库和密码放在本机的 %USERPROFILE%\.st-player\android-signing.properties（不进仓库）。
// 没有这个文件时（别人自己编译）release 版用调试签名，能装但不能覆盖官方版本
val signingFile = File(System.getProperty("user.home"), ".st-player/android-signing.properties")
val signing = Properties().apply { if (signingFile.exists()) signingFile.inputStream().use { load(it) } }

android {
    namespace = "com.stplayer.android"
    compileSdk = 37  // 新版 Compose、Navigation 要求至少按 API 37 编译（不影响能装的系统版本）

    defaultConfig {
        applicationId = "com.stplayer.android"
        minSdk = 26
        targetSdk = 36
        versionCode = 13
        versionName = "0.4.8"
        // 钥匙服务器（账号、同步与自动更新），和电脑版的 MP_VAULT_SERVER_URL 对应；
        // 可在 gradle.properties 中配置 stPlayerServerUrl / stPlayerDirectServerUrl 或通过环境变量注入，留空表示不启用云端服务
        val serverUrl = (project.findProperty("stPlayerServerUrl") as String?)
            ?: System.getenv("ST_PLAYER_SERVER")
            ?: ""
        val directServerUrl = (project.findProperty("stPlayerDirectServerUrl") as String?)
            ?: System.getenv("ST_PLAYER_DIRECT_SERVER")
            ?: ""
        buildConfigField("String", "SERVER_URL", "\"$serverUrl\"")
        buildConfigField("String", "DIRECT_SERVER_URL", "\"$directServerUrl\"")
    }

    signingConfigs {
        if (signing.isNotEmpty()) {
            create("release") {
                storeFile = File(signing.getProperty("storeFile"))
                storePassword = signing.getProperty("storePassword")
                keyAlias = signing.getProperty("keyAlias")
                keyPassword = signing.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
        }
    }

    buildFeatures {
        compose = true
        buildConfig = true
    }

    // JVM 单元测试里 android.util.Log 这类系统方法返回默认值（不然一调用就报 "not mocked"）
    testOptions {
        unitTests.isReturnDefaultValues = true
        unitTests.isIncludeAndroidResources = true  // 截图测试要用到应用的资源（Robolectric）
        // 界面截图测试（screenshots 包）平时不跑：要下载模拟用的安卓系统、每张图几秒。
        // 要看界面时：./gradlew testDebugUnitTest -Pscreenshots，图片在 app/build/screenshots/
        unitTests.all { test ->
            if (!project.hasProperty("screenshots")) test.exclude("com/stplayer/android/screenshots/**")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation(platform(libs.compose.bom))
    implementation(libs.compose.ui)
    implementation(libs.compose.material3)
    implementation(libs.compose.material.icons)
    implementation(libs.compose.ui.tooling.preview)
    implementation(libs.activity.compose)
    implementation(libs.lifecycle.viewmodel.compose)
    implementation(libs.lifecycle.runtime.compose)
    implementation(libs.navigation.compose)
    implementation(libs.media3.exoplayer)
    implementation(libs.media3.exoplayer.hls)
    implementation(libs.media3.datasource.okhttp)
    implementation(libs.media3.ui)
    implementation(libs.okhttp)
    implementation(libs.coil.compose)
    implementation(libs.coil.network.okhttp)
    implementation(libs.kotlinx.serialization.json)
    implementation(libs.kotlinx.coroutines.android)

    testImplementation(libs.junit)
    testImplementation(platform(libs.compose.bom))
    testImplementation(libs.robolectric)
    testImplementation(libs.compose.ui.test.junit4)
    debugImplementation(libs.compose.ui.test.manifest)  // 截图测试起的空白界面；只进调试版，不进发布版
}
