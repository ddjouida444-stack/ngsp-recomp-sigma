import java.util.Properties

plugins {
    id("com.android.application")
}

// assinatura do release fora do git (ver signingConfigs)
val assinatura = Properties().apply {
    val f = rootProject.file("assinatura.properties")
    if (f.isFile) f.inputStream().use { load(it) }
}

// as .so vêm dos scripts (build-android-modules.sh e build-android-runtime.sh): o Gradle só empacota
val nativeLibs = rootProject.file("../build/lib")

android {
    namespace = "com.luisxl.sfxt"
    compileSdk = 36
    buildToolsVersion = "36.0.0"

    defaultConfig {
        applicationId = "com.luisxl.sfxt"
        minSdk = 28 // AAudio e Vulkan 1.1 de verdade
        targetSdk = 35
        versionCode = 11
        versionName = "0.3.8"
        ndk { abiFilters += listOf("arm64-v8a") }
    }
    sourceSets["main"].jniLibs.directories.add("src/main/jniLibs")
    // Chave de release própria: a assinatura é a "impressão digital" que o código nativo confere (anti-reupload).
    // A chave e as senhas ficam fora do git, em android/assinatura.properties (storeFile, storePassword, keyAlias,
    // keyPassword). Sem esse arquivo o release sai com a chave de depuração (e o aviso anti-reupload aparece no jogo).
    signingConfigs {
        if (assinatura.getProperty("storeFile") != null) {
            create("release") {
                storeFile = rootProject.file(assinatura.getProperty("storeFile"))
                storePassword = assinatura.getProperty("storePassword")
                keyAlias = assinatura.getProperty("keyAlias")
                keyPassword = assinatura.getProperty("keyPassword")
            }
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    packaging {
        // extraídas no disco: o vitart abre os módulos pelo caminho (e o LoadExec confere se o arquivo existe)
        jniLibs.useLegacyPackaging = true
    }
}

// copia as .so prontas para o lugar que o empacotador lê
val copyNative by tasks.registering(Copy::class) {
    from(nativeLibs) { include("*.so") }
    into("src/main/jniLibs/arm64-v8a")
}
val copyAssets by tasks.registering(Copy::class) {
    from(rootProject.file("../build/link.hlevars.txt"))
    into("src/main/assets")
}
tasks.named("preBuild") { dependsOn(copyNative, copyAssets) }
