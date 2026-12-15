// ST-Player 安卓版：原生 Kotlin + Jetpack Compose + Media3（ExoPlayer）。
// 和电脑版共用钥匙服务器（账号、同步）和视频源（苹果CMS 接口），格式见仓库根目录的 README 和 server/README.md
pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}

rootProject.name = "ST-Player"
include(":app")
