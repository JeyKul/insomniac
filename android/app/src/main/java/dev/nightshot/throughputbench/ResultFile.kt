package dev.nightshot.throughputbench

import android.content.Context
import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import androidx.core.content.FileProvider
import java.io.File
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.MessageDigest
import java.security.Signature
import java.security.spec.ECGenParameterSpec
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone
import java.util.UUID

/**
 * Result files for the Telegram bot (docs/RESULT_FORMAT.md): a readable JSON
 * payload, the engine proof for its exact text, and an Android Keystore key
 * attestation. For every file a fresh EC P-256 key is created in the secure
 * hardware with the payload hash as attestation challenge; it signs the
 * payload, its certificate chain proves the key lives in TEE/StrongBox and
 * belongs to this app as signed by the official release key. No Google
 * service is involved, and unlocked bootloaders still work (the chain just
 * says so).
 */
object ResultFile {
    data class Test(
        val phase: String,  // single, multi, gpu
        val id: Int,
        val name: String,
        val unit: String,
        val throughput: Double,
        val score: Double,
        val valid: Boolean,
        // Extra fields of memory measurements (category, kernel, sizes, latency).
        val extra: List<Pair<String, Any>> = emptyList()
    )

    data class Result(
        val kind: String,   // cpu, gpu, memory
        val scoreVersion: String,
        val api: String?,   // gpu only: vulkan, opengl
        val scores: List<Pair<String, Double>>,
        val tests: List<Test>,
        val settings: List<Pair<String, Double>>,
        val gpuName: String = "",
        // "optimized": Score Builder (best of many runs per workload), listed separately.
        val mode: String = "standard"
    )

    private const val KEY_ALIAS = "insomniac-result"

    // Throughput units of the ten CPU workloads (as ins_workload_unit in the engine).
    private val CPU_UNITS = listOf(
        "pixels/s", "solves/s", "bytes/s", "pixels/s", "pair interactions/s", "FP32 lattice-cell updates/s",
        "field-cell updates/s", "finite-element DOF iterations/s", "network events/s", "input bytes/s (DEFLATE round-trip)"
    )

    fun cpuUnit(id: Int): String = CPU_UNITS.getOrElse(id) { "" }

    /** Writes the file into the app cache and returns it. Runs the engine proof: call off the UI thread. */
    fun write(context: Context, result: Result): File {
        val payload = payloadText(result, deviceId(context))
        val bytes = payload.toByteArray(Charsets.UTF_8)
        val hash = MessageDigest.getInstance("SHA-256").digest(bytes)
        val seed = hash.joinToString("") { "%02x".format(it) }
        val proof = BenchmarkNative.resultProof(seed)
        // Key attestation needs Android 7; older phones export the proof only (status "checked").
        val attestation = if (Build.VERSION.SDK_INT >= 24) try { attest(bytes, hash) } catch (_: Exception) { null } else null
        val text = buildString {
            append("{\n  \"format\": \"insomniac-result/1\",\n  \"payload\": ")
            append(payload)
            append(",\n  \"proof\": ").append(proof)
            if (attestation != null) append(",\n  \"attestation\": ").append(attestation)
            append("\n}\n")
        }
        val dir = File(context.cacheDir, "results").apply { mkdirs() }
        dir.listFiles()?.forEach { it.delete() }
        val stamp = SimpleDateFormat("yyyy-MM-dd'T'HH-mm-ss'Z'", Locale.ROOT).apply { timeZone = TimeZone.getTimeZone("UTC") }
            .format(Date())
        return File(dir, "insomniac-${result.kind}-$stamp.insomniac.json").apply { writeText(text, Charsets.UTF_8) }
    }

    /** Share sheet for the file (Telegram: send it to the Insomniac bot). */
    fun share(context: Context, file: File) {
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.results", file)
        val send = Intent(Intent.ACTION_SEND)
            .setType("application/json")
            .putExtra(Intent.EXTRA_STREAM, uri)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        context.startActivity(Intent.createChooser(send, "Send result to the Insomniac bot"))
    }

    // ---- Telegram: the Insomniac results bot

    const val BOT_USERNAME = "ins0_mniacbot"

    /** Installed Telegram apps (official, X, forks): everything that opens tg:// links. */
    fun telegramApps(context: Context): List<String> =
        context.packageManager.queryIntentActivities(Intent(Intent.ACTION_VIEW, Uri.parse("tg://resolve?domain=$BOT_USERNAME")), 0)
            .map { it.activityInfo.packageName }.distinct()

    /** Opens the bot chat in Telegram, or t.me in the browser without Telegram. */
    fun openBot(context: Context) {
        val app = Intent(Intent.ACTION_VIEW, Uri.parse("tg://resolve?domain=$BOT_USERNAME&start=app"))
        try {
            context.startActivity(app)
        } catch (_: ActivityNotFoundException) {
            context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("https://t.me/$BOT_USERNAME?start=app")))
        }
    }

    /**
     * Hands the file to Telegram only (Telegram's chat picker opens; the bot is
     * at the top once its chat was started). Telegram cannot preselect a chat.
     */
    fun sendToTelegram(context: Context, file: File, apps: List<String>) {
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.results", file)
        val intents = apps.map { pkg ->
            Intent(Intent.ACTION_SEND).setType("application/json").setPackage(pkg)
                .putExtra(Intent.EXTRA_STREAM, uri)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        if (intents.size == 1) {
            context.startActivity(intents[0])
        } else {
            context.startActivity(Intent.createChooser(intents[0], "Send to the Insomniac bot")
                .putExtra(Intent.EXTRA_INITIAL_INTENTS, intents.drop(1).toTypedArray()))
        }
    }

    @androidx.annotation.RequiresApi(24)
    private fun attest(payload: ByteArray, challenge: ByteArray): String {
        val keyStore = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        var strongBox = false
        fun generate(useStrongBox: Boolean) {
            val spec = KeyGenParameterSpec.Builder(KEY_ALIAS, KeyProperties.PURPOSE_SIGN)
                .setAlgorithmParameterSpec(ECGenParameterSpec("secp256r1"))
                .setDigests(KeyProperties.DIGEST_SHA256)
                .setAttestationChallenge(challenge)
            if (useStrongBox && Build.VERSION.SDK_INT >= 28) spec.setIsStrongBoxBacked(true)
            KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, "AndroidKeyStore").apply {
                initialize(spec.build())
                generateKeyPair()
            }
        }
        try {
            generate(useStrongBox = true)
            strongBox = Build.VERSION.SDK_INT >= 28
        } catch (_: Exception) {
            generate(useStrongBox = false)  // no StrongBox: the TEE
        }
        try {
            val key = keyStore.getKey(KEY_ALIAS, null) as java.security.PrivateKey
            val signature = Signature.getInstance("SHA256withECDSA").run {
                initSign(key)
                update(payload)
                sign()
            }
            val chain = keyStore.getCertificateChain(KEY_ALIAS) ?: error("no attestation chain")
            val b64 = { data: ByteArray -> Base64.encodeToString(data, Base64.NO_WRAP) }
            return buildString {
                append("{\n    \"alg\": \"SHA256withECDSA\",\n    \"signature\": \"").append(b64(signature)).append("\",\n")
                append("    \"strongBox\": ").append(strongBox).append(",\n    \"chain\": [\n")
                chain.forEachIndexed { i, cert ->
                    append("      \"").append(b64(cert.encoded)).append('"')
                    append(if (i < chain.size - 1) ",\n" else "\n")
                }
                append("    ]\n  }")
            }
        } finally {
            keyStore.deleteEntry(KEY_ALIAS)
        }
    }

    // ---- payload: readable JSON, written by hand so the layout is stable

    private fun str(s: String): String = buildString {
        append('"')
        for (c in s) when {
            c == '"' || c == '\\' -> append('\\').append(c)
            c == '\n' -> append("\\n")
            c >= ' ' -> append(c)
        }
        append('"')
    }

    private fun num(v: Double): String = if (v.isFinite()) String.format(Locale.ROOT, "%.6f", v) else "0"

    // Samsung: "SM-S928BZVHEUX" = model SM-S928B + colour ZV + region. Used by the
    // results site to show the official product image in the device's colour.
    private fun samsungColorCode(): String {
        if (!Build.MANUFACTURER.equals("samsung", ignoreCase = true)) return ""
        val code = try {
            Class.forName("android.os.SystemProperties").getMethod("get", String::class.java)
                .invoke(null, "ril.product_code") as? String ?: ""
        } catch (_: Exception) { "" }
        if (!code.startsWith(Build.MODEL) || code.length < Build.MODEL.length + 2) return ""
        val color = code.substring(Build.MODEL.length, Build.MODEL.length + 2)
        return if (color.all { it in 'A'..'Z' }) color else ""
    }

    /**
     * Anonymous device ID for the results site (keeps two people's identical
     * phones apart): a hash of ANDROID_ID, which is already private to this
     * app's signing key from Android 8 on. Changes with a factory reset.
     */
    private fun deviceId(context: Context): String {
        val androidId = try {
            android.provider.Settings.Secure.getString(context.contentResolver, android.provider.Settings.Secure.ANDROID_ID)
        } catch (_: Exception) { null }
        if (androidId.isNullOrBlank()) return ""
        val hash = MessageDigest.getInstance("SHA-256").digest("insomniac-device/1|$androidId".toByteArray(Charsets.UTF_8))
        return hash.take(8).joinToString("") { "%02x".format(it) }
    }

    private fun payloadText(r: Result, deviceId: String): String {
        val created = SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", Locale.ROOT).apply { timeZone = TimeZone.getTimeZone("UTC") }
            .format(Date())
        val soc = if (Build.VERSION.SDK_INT >= 31) listOf(Build.SOC_MANUFACTURER, Build.SOC_MODEL)
            .filter { it.isNotBlank() && it != Build.UNKNOWN }.joinToString(" ") else Build.HARDWARE
        return buildString {
            append("{\n")
            append("    \"kind\": ").append(str(r.kind)).append(",\n")
            append("    \"mode\": ").append(str(r.mode)).append(",\n")
            append("    \"runId\": ").append(str(UUID.randomUUID().toString())).append(",\n")
            append("    \"createdAt\": ").append(str(created)).append(",\n")
            append("    \"app\": {\n")
            append("      \"name\": \"Insomniac\",\n")
            append("      \"version\": ").append(str(BuildConfig.VERSION_NAME)).append(",\n")
            append("      \"versionCode\": ").append(BuildConfig.VERSION_CODE).append(",\n")
            append("      \"engine\": ").append(str(BuildConfig.VERSION_NAME)).append(",\n")
            append("      \"platform\": \"android\",\n")
            append("      \"frontend\": \"app\"\n")
            append("    },\n")
            append("    \"device\": {\n")
            append("      \"id\": ").append(str(deviceId)).append(",\n")
            append("      \"manufacturer\": ").append(str(Build.MANUFACTURER)).append(",\n")
            append("      \"model\": ").append(str(Build.MODEL)).append(",\n")
            append("      \"color\": ").append(str(samsungColorCode())).append(",\n")
            append("      \"soc\": ").append(str(soc)).append(",\n")
            append("      \"cpu\": ").append(str(Build.HARDWARE)).append(",\n")
            append("      \"cores\": ").append(Runtime.getRuntime().availableProcessors()).append(",\n")
            append("      \"os\": ").append(str("Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})")).append(",\n")
            append("      \"gpu\": ").append(str(r.gpuName)).append("\n")
            append("    },\n")
            val soc = if (Build.VERSION.SDK_INT >= 31) Build.SOC_MODEL.takeIf { it != Build.UNKNOWN } ?: "" else ""
            val board = listOf(Build.MANUFACTURER.replaceFirstChar { it.uppercase() }, Build.BOARD, soc.takeIf { it != Build.BOARD } ?: "")
                .filter { it.isNotBlank() }.joinToString(" ")
            append("    \"system\": ").append(BenchmarkNative.systemDetails(board, Build.BOOTLOADER)).append(",\n")
            append("    \"scoreVersion\": ").append(str(r.scoreVersion)).append(",\n")
            if (r.api != null) append("    \"api\": ").append(str(r.api)).append(",\n")
            append("    \"scores\": {")
            append(r.scores.joinToString(", ") { "${str(it.first)}: ${num(it.second)}" })
            append("},\n    \"tests\": [\n")
            r.tests.forEachIndexed { i, t ->
                append("      {\"phase\": ").append(str(t.phase)).append(", \"id\": ").append(t.id)
                append(", \"name\": ").append(str(t.name)).append(", \"unit\": ").append(str(t.unit))
                append(", \"throughput\": ").append(num(t.throughput)).append(", \"score\": ").append(num(t.score))
                append(", \"valid\": ").append(t.valid)
                for ((key, value) in t.extra) {
                    append(", ").append(str(key)).append(": ")
                    when (value) {
                        is String -> append(str(value))
                        is Double -> append(num(value))
                        is Float -> append(num(value.toDouble()))
                        else -> append(value.toString())  // Int, Long, Boolean
                    }
                }
                append('}')
                append(if (i < r.tests.size - 1) ",\n" else "\n")
            }
            append("    ],\n    \"settings\": {")
            append(r.settings.joinToString(", ") { "${str(it.first)}: ${num(it.second)}" })
            append("}\n  }")
        }
    }
}
