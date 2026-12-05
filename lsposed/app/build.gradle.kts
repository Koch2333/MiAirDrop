import java.util.Properties

plugins { id("com.android.application") }

// Same signing scheme as HyperHDRFix: keystore.properties, else CI environment.
val keystorePropertiesFile = rootProject.file("keystore.properties")
val keystoreProperties = Properties()
if (keystorePropertiesFile.isFile) {
    keystorePropertiesFile.inputStream().use { keystoreProperties.load(it) }
}

fun signingProperty(name: String): String? =
    keystoreProperties.getProperty(name)?.takeIf { it.isNotBlank() }

val localKeystoreFile = signingProperty("storeFile")
val localKeystorePassword = signingProperty("storePassword")
val localKeyAlias = signingProperty("keyAlias")
val localKeyPassword = signingProperty("keyPassword")
val hasLocalSigningConfig = listOf(
    localKeystoreFile, localKeystorePassword, localKeyAlias, localKeyPassword,
).all { it != null }

val envKeystoreFile = System.getenv("SIGNING_KEY")
val envKeystorePassword = System.getenv("KEYSTORE_PASSWORD")
val envAlias = System.getenv("ALIAS")
val envKeyPassword = System.getenv("KEY_PASSWORD")
val hasEnvSigningConfig = listOf(
    envKeystoreFile, envKeystorePassword, envAlias, envKeyPassword,
).all { !it.isNullOrBlank() }

android {
    namespace = "io.github.wxxsfxyzm.miairdrop.coex"
    compileSdk = 37
    defaultConfig {
        applicationId = "io.github.wxxsfxyzm.miairdrop.coex"
        minSdk = 35
        targetSdk = 37
        versionCode = 2026120502
        versionName = "1.1.0"
        ndk { abiFilters += "arm64-v8a" }
    }
    signingConfigs {
        create("release") {
            if (hasLocalSigningConfig) {
                // A relative storeFile resolves next to the real (possibly linked) properties file.
                storeFile = keystorePropertiesFile.canonicalFile.parentFile.resolve(localKeystoreFile!!)
                storePassword = localKeystorePassword
                keyAlias = localKeyAlias
                keyPassword = localKeyPassword
            } else if (hasEnvSigningConfig) {
                storeFile = file(envKeystoreFile!!)
                storePassword = envKeystorePassword
                keyAlias = envAlias
                keyPassword = envKeyPassword
            }
        }
    }
    buildTypes {
        getByName("debug") {
            if (hasLocalSigningConfig || hasEnvSigningConfig) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
        getByName("release") {
            isMinifyEnabled = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            if (hasLocalSigningConfig || hasEnvSigningConfig) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    buildFeatures { buildConfig = true }
    packaging { jniLibs.useLegacyPackaging = false }
}

androidComponents {
    onVariants(selector().withBuildType("release")) { variant ->
        // DexKit uses Kotlin stdlib code but does not need its reflection metadata.
        variant.packaging.resources.excludes.addAll("kotlin/**", "META-INF/*.kotlin_module")
    }
}

dependencies {
    implementation("org.luckypray:dexkit:2.3.1")
    compileOnly("io.github.libxposed:api:102.0.0")
}
