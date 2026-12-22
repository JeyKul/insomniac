package dev.nightshot.throughputbench

import android.app.ActivityManager
import android.content.Intent
import android.net.Uri
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLSurface
import android.opengl.GLES20
import android.os.Build
import android.os.Bundle
import android.os.Looper
import android.os.SystemClock
import android.view.WindowManager
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.UUID
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.math.exp
import kotlin.math.ln

class MainActivity : ComponentActivity() {
    private val executor = Executors.newSingleThreadExecutor()

    private val screenElements = mutableStateListOf<UiElement>()
    private var screenTitle by mutableStateOf("Insomniac")
    private var showSettingsButton by mutableStateOf(false)
    private var cooldownSeconds by mutableIntStateOf(4)
    private var cpuRunModeIndex by mutableIntStateOf(0)
    private var memoryScopeSelection by mutableIntStateOf(0)
    // GPU benchmark API: 0 Vulkan, 1 OpenGL ES (3.1), 2 OpenGL ES 3.0 (BenchmarkNative.GPU_API_*). Persisted.
    private var gpuApi = BenchmarkNative.GPU_API_VULKAN
    private var memoryCpuSelection by mutableIntStateOf(0)
    private var memoryTestSelection by mutableIntStateOf(0)
    private var developerCpuSelection by mutableIntStateOf(0)
    private var scoreBuilderDelaySeconds by mutableIntStateOf(0)
    private var scoreBuilderCpuId: Int? = null
    private var scoreBuilderBusy by mutableStateOf(false)
    private var progressCanCancel = true
    private var scoreBuilderLastCompletedAtMs = 0L
    private var scoreBuilderStartWallMs = 0L
    private var scoreBuilderStartElapsedMs = 0L
    private val scoreBuilderBest = linkedMapOf<Pair<String, Int>, CpuResult>()
    // 0.9.7 leaderboard: selected results tab and where Compare returns to.
    private var resultsTab = 0
    private var compareReturn: (() -> Unit)? = null

    // Any benchmark run (and the startup prebench) keeps the screen on: when
    // the display turns off Android moves the app from the top-app cpuset to
    // a background cpuset, which rewrites every thread's affinity and used to
    // void the run. The window is also dimmed meanwhile to cut heat and power.
    // Both are undone as soon as nothing is running.
    @Volatile private var running = false
        set(value) {
            field = value
            refreshKeepScreenOn()
        }
    @Volatile private var startupCalibrating = false
        set(value) {
            field = value
            refreshKeepScreenOn()
        }
    // Single-core target chosen from the startup prebench, while every CPU was
    // activated and measured. It is not re-picked from whichever cores happen
    // to be online later, so hotplug cannot move the test to a LITTLE core.
    @Volatile private var singleCoreTargetCpu: Int? = null
    @Volatile private var prebenchSnapshot: List<Cpu> = emptyList()
    private var brightnessBeforeRun: Float? = null
    @Volatile private var cancelRequested = false
    @Volatile private var startupGeneration = 0
    private val coreProfiles = linkedMapOf<Int, CoreProfile>()
    @Volatile private var inventoryAffinityKnown = true
    private val cpuInterTestCooldownMs: Long
        get() = cooldownSeconds.coerceIn(0, 10) * 1000L

    private var homeSection = HomeSection.CPU
    private var memoryCpuIds: List<Int> = emptyList()
    private var developerCpuIds: List<Int> = emptyList()

    private enum class HomeSection { CPU, GPU, MEMORY }
    private enum class MemoryRunKind { FULL, CACHE, STREAM, LATENCY }

    private data class Cpu(
        val id: Int,
        val present: Boolean,
        val presenceKnown: Boolean,
        val possibleFallback: Boolean,
        val possible: Boolean,
        val online: Boolean,
        val onlineKnown: Boolean,
        val allowed: Boolean,
        val affinityKnown: Boolean,
        val capacity: Long,
        val clusterId: Long,
        val performanceIndex: Double? = null,
        val tier: String = "UNCLASSIFIED",
        val tierConfidence: String = "LOW"
    ) {
        // Runnable describes the current online/affinity snapshot only.
        // Standard scores use only this live set. The Developer override may
        // request any kernel-possible CPU and can legitimately fail if offline
        // or excluded by the app's cpuset.
        val runnable: Boolean
            get() = online && allowed

        val availability: String
            get() = when {
                possibleFallback && !online -> "POSSIBLE · OFFLINE / UNVERIFIED"
                !presenceKnown && !online -> "PRESENCE UNKNOWN"
                !onlineKnown -> if (runnable) "AVAILABLE · ONLINE STATE UNKNOWN" else "UNAVAILABLE"
                !online -> "OFFLINE"
                !allowed -> "ONLINE · SYSTEM RESTRICTED"
                possibleFallback -> "AVAILABLE · PRESENCE INFERRED"
                else -> "AVAILABLE"
            }
    }

    private data class CoreProfile(
        val compiler: Double,
        val aes: Double,
        val sgemm: Double,
        val busyPercent: Double,
        val completedAt: Long
    )

    private data class PrebenchSummary(
        val possibleCpuCount: Int,
        val workerCount: Int,
        val profiledCount: Int,
        val activationMs: Int,
        val cpuListSource: String
    )

    private data class CpuWorkload(val id: Int, val name: String)

    private data class CpuResult(
        val workloadId: Int,
        val name: String,
        val mode: String,
        val throughput: Double,
        val cpuId: Int?,
        val affinityApplied: Boolean,
        val executionCpu: Int,
        val executionCpus: List<Int>,
        val executionCpusEnd: List<Int>,
        val expectedCpus: List<Int>,
        val threadsUsed: Int,
        val coreTier: String = "UNKNOWN",
        val corePerformanceIndex: Double? = null,
        val storedScore: Double? = null,
        // Baseline the stored score belongs to. Fresh results carry the
        // current baseline; records from older versions keep their own tag.
        val scoreVersion: String = Baseline.VERSION,
        val pinAttempts: Int = 0,
        val pinErrno: Int = 0,
        val affinityMaskAfterPin: Int = -1,
        val affinityMaskAtWarmupEnd: Int = -1,
        val affinityMaskAtMeasureStart: Int = -1,
        val affinityMaskAtMeasureEnd: Int = -1,
        val nativeAffinityError: String = "",
        // 0.9.3b placement diagnostics. Records written by older versions
        // default to tolerantPlacement = false and keep their original rules.
        val tolerantPlacement: Boolean = false,
        val coresExpected: Int = 0,
        val placementEvents: Int = 0,
        val repins: Int = 0,
        val discardedSlices: Int = 0,
        val unavailableCpus: List<Int> = emptyList(),
        val restrictedCpus: List<Int> = emptyList(),
        val aesImplementation: String = ""
    ) {
        val isMulti: Boolean get() = mode == "MULTI"
        val partial: Boolean get() = isMulti && coresExpected > threadsUsed
        val valid: Boolean
            get() = if (!affinityApplied) false
            else if (tolerantPlacement && isMulti) {
                // The native runner re-pins any worker the kernel moves and
                // counts all delivered work, so a momentary migration at the
                // start/end sample no longer voids a multi-core result.
                threadsUsed > 0 && (expectedCpus.isEmpty() || threadsUsed == expectedCpus.size)
            } else if (expectedCpus.isNotEmpty()) {
                val startMatches = executionCpus.toSet() == expectedCpus.toSet() &&
                    executionCpus.size == expectedCpus.size && executionCpus.all { it >= 0 }
                val endMatches = executionCpusEnd.toSet() == expectedCpus.toSet() &&
                    executionCpusEnd.size == expectedCpus.size && executionCpusEnd.all { it >= 0 }
                threadsUsed == expectedCpus.size && startMatches && endMatches
            } else if (isMulti) threadsUsed > 0 && executionCpus.size == threadsUsed &&
                executionCpus.distinct().size == threadsUsed && executionCpus.all { it >= 0 }
            else cpuId != null && executionCpu == cpuId
    }

    private data class MemoryResult(
        val category: String,
        val kernelId: Int,
        val kernel: String,
        val arrayBytes: Long,
        val totalWorkingSetBytes: Long,
        val throughputBytesPerSec: Double,
        val logicalBytes: Long,
        val elapsedSeconds: Double,
        val mode: String,
        val cpuId: Int?,
        val threadsUsed: Int,
        val affinityApplied: Boolean,
        val executionCpu: Int,
        val executionCpus: List<Int>,
        val executionCpusEnd: List<Int>,
        val expectedCpus: List<Int>,
        val latencyNs: Double? = null,
        val perThreadArrays: Boolean = false
    ) {
        val valid: Boolean
            get() = if (!affinityApplied) false
            else if (category == "LATENCY") latencyNs != null && latencyNs > 0.0 &&
                cpuId != null && executionCpu == cpuId
            else if (expectedCpus.isNotEmpty()) {
                val startMatches = executionCpus.toSet() == expectedCpus.toSet() &&
                    executionCpus.size == expectedCpus.size && executionCpus.distinct().size == expectedCpus.size &&
                    executionCpus.all { it >= 0 }
                val endMatches = executionCpusEnd.toSet() == expectedCpus.toSet() &&
                    executionCpusEnd.size == expectedCpus.size && executionCpusEnd.distinct().size == expectedCpus.size &&
                    executionCpusEnd.all { it >= 0 }
                threadsUsed == expectedCpus.size && startMatches && endMatches
            } else if (mode == "MULTI") threadsUsed > 0 && executionCpus.size == threadsUsed &&
                executionCpus.distinct().size == threadsUsed && executionCpus.all { it >= 0 }
            else cpuId != null && executionCpu == cpuId
    }

    private data class MemoryPlan(
        val category: String,
        val kernelId: Int,
        val kernelName: String,
        val arrayBytes: Long,
        val durationMs: Int,
        val label: String,
        val perThreadArrays: Boolean = false
    )

    private companion object {
        const val GPU_WIDTH = 1920
        const val GPU_HEIGHT = 1080
        const val GPU_WARMUP_MS = 2000
        const val GPU_DURATION_MS = 10000
        const val GPU_TEST_WARMUP_MS = 1000
        const val GPU_TEST_DURATION_MS = 3000
        const val GPU_REST_MS = 3000
    }

    private val cpuWorkloads = listOf(
        CpuWorkload(0, "Video encoding · x264-inspired"),
        CpuWorkload(1, "Min-cost route planning · MCF-inspired"),
        CpuWorkload(2, "AES-256 CTR · hardware AES where available"),
        CpuWorkload(3, "Ray tracing · POV-Ray-inspired"),
        CpuWorkload(4, "Molecular dynamics · NAMD-inspired"),
        CpuWorkload(5, "FP32 lattice fluid simulation · LBM-inspired"),
        CpuWorkload(6, "Tensor-field evolution · BSSN-inspired"),
        CpuWorkload(7, "Finite-element tomography solver · Parest-inspired"),
        CpuWorkload(8, "Discrete-event network simulation · OMNeT++-inspired"),
        CpuWorkload(9, "High-compression data pipeline · XZ-class")
    )

    private val streamKernels = listOf(
        0 to "COPY",
        1 to "SCALE",
        2 to "ADD",
        3 to "TRIAD"
    )

    private var cpus: List<Cpu> = emptyList()

    @Deprecated("Deprecated in Android; use system back navigation")
    override fun onBackPressed() {
        if (running) {
            cancelRequested = true
            BenchmarkNative.cancelSingleCoreSuite()
            BenchmarkNative.cancelGpu()
            return
        }
        when (screenTitle) {
            "Settings" -> buildHome(homeSection)
            "About app", "Phone Info", "Developer settings" -> showSettingsMenu()
            "Build information", "Score Builder" -> showDeveloperSettings()
            "Benchmark history" -> buildHome(homeSection)
            "Developer override details", "Optimized Score Builder results", "CPU run details", "Memory run details", "Legacy run details" -> showHistory()
            "Benchmark results" -> buildHome(HomeSection.CPU)
            "Optimized results" -> showDeveloperSettings()
            "Memory benchmark results" -> buildHome(HomeSection.MEMORY)
            "GPU benchmark results" -> buildHome(HomeSection.GPU)
            "Compare" -> compareReturn?.invoke() ?: buildHome(HomeSection.CPU)
            else -> super.onBackPressed()
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        cooldownSeconds = getSharedPreferences("app_settings", MODE_PRIVATE)
            .getInt("cpu_cooldown_seconds", 4).coerceIn(0, 10)
        scoreBuilderDelaySeconds = getSharedPreferences("app_settings", MODE_PRIVATE)
            .getInt("score_builder_delay_seconds", 0).coerceIn(0, 600)
        gpuApi = getSharedPreferences("app_settings", MODE_PRIVATE)
            // Vulkan exists from Android 7; older phones start on OpenGL ES.
            .getInt("gpu_api", if (Build.VERSION.SDK_INT >= 24) BenchmarkNative.GPU_API_VULKAN else BenchmarkNative.GPU_API_OPENGL)
            .coerceIn(0, 2)
        scoreBuilderCpuId = getSharedPreferences("score_builder", MODE_PRIVATE).getInt("target_cpu", -1).takeIf { it >= 0 }
        scoreBuilderLastCompletedAtMs = scoreBuilderPreferences().getLong("last_completed_at_wall_ms", 0L)
        loadScoreBuilderBest()
        setContent {
            InsomniacTheme {
                InsomniacScreen(
                    title = screenTitle,
                    showSettings = showSettingsButton,
                    onSettings = { showSettingsMenu() },
                    elements = screenElements
                )
            }
        }
        runStartupTopologyCalibration()
    }

    private fun refreshKeepScreenOn() {
        val apply = Runnable {
            if (isFinishing || isDestroyed) return@Runnable
            // Read the live state here so out-of-order posts cannot leave a
            // stale value behind.
            val attrs = window.attributes
            if (running || startupCalibrating) {
                window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                if (brightnessBeforeRun == null) brightnessBeforeRun = attrs.screenBrightness
                attrs.screenBrightness = 0.05f  // window-only override, no permission needed
            } else {
                window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                brightnessBeforeRun?.let { attrs.screenBrightness = it }
                brightnessBeforeRun = null
            }
            window.attributes = attrs
        }
        if (Looper.myLooper() == Looper.getMainLooper()) apply.run() else runOnUiThread(apply)
    }

    /**
     * Classification as seen during the startup prebench: every CPU that the
     * prebench pinned and measured was online and app-runnable at that moment,
     * even if a hotplug governor has unplugged it again since.
     */
    private fun prebenchClassification(inventory: List<Cpu>): List<Cpu> {
        val measured = synchronized(coreProfiles) { coreProfiles.keys.toSet() }
        if (measured.isEmpty()) return emptyList()
        return classifyCpus(inventory.map { cpu ->
            if (cpu.id in measured) cpu.copy(online = true, onlineKnown = true, allowed = true) else cpu
        })
    }

    /**
     * Strongest measured core; among cores of the same tier within 5% of it
     * (identical cores separated only by noise) the lowest CPU ID is used,
     * so the target stays the same from run to run.
     */
    private fun pickSingleCoreTarget(snapshot: List<Cpu>): Int? {
        val measured = snapshot.filter { (it.performanceIndex ?: 0.0) > 0.0 }
        val best = measured.maxByOrNull { it.performanceIndex ?: 0.0 } ?: return null
        val bestIndex = best.performanceIndex ?: return best.id
        return measured
            .filter { it.tier == best.tier && (it.performanceIndex ?: 0.0) >= bestIndex * 0.95 }
            .minOfOrNull { it.id } ?: best.id
    }

    private fun updateSingleCoreTargetFromPrebench(inventory: List<Cpu>) {
        val snapshot = prebenchClassification(inventory)
        prebenchSnapshot = snapshot
        singleCoreTargetCpu = pickSingleCoreTarget(snapshot)
    }

    /** Startup target if the prebench produced one, else the 0.9.0 rule. */
    private fun automaticSingleCoreCpu(possibleIds: Set<Int>): Int? =
        singleCoreTargetCpu?.takeIf { it in possibleIds } ?: strongestProfiledRunnableCpu()?.id

    private fun baseLayout(title: String, withSettings: Boolean = false) {
        screenTitle = title
        showSettingsButton = withSettings
        screenElements.clear()
    }

    private fun addText(
        text: String,
        size: Float = 16f,
        color: Int? = null,
        warning: Boolean = false,
        success: Boolean = false
    ) {
        screenElements += UiElement.Text(text, size, color, warning, success)
    }

    private fun addInfoLine(label: String, value: String) {
        screenElements += UiElement.Info(label, value.ifBlank { "Not exposed by this device" })
    }

    private fun addAction(label: String, primary: Boolean = false, onClick: () -> Unit) {
        screenElements += UiElement.Action(cleanActionLabel(label), onClick, primary)
    }

    private fun cleanActionLabel(label: String): String {
        val words = label.replace('_', ' ').lowercase(Locale.ROOT).split(Regex("\\s+"))
        return words.joinToString(" ") { word ->
            when (word) {
                "cpu" -> "CPU"; "gpu" -> "GPU"; "aes" -> "AES"; "fp32" -> "FP32"; "api" -> "API"
                "ui" -> "UI"; "ram" -> "RAM"; "soc" -> "SoC"; "id" -> "ID"
                else -> word.replaceFirstChar { it.uppercase() }
            }
        }
    }

    private fun addChoice(label: String, options: List<String>, selected: Int, onSelected: (Int) -> Unit) {
        if (options.isNotEmpty()) screenElements += UiElement.Choice(label, options, selected.coerceIn(0, options.lastIndex), onSelected)
    }

    private fun addSlider(label: String, value: Int, minimum: Int, maximum: Int, suffix: String, onChange: (Int) -> Unit) {
        screenElements += UiElement.SliderSetting(label, value, minimum, maximum, suffix, onChange)
    }

    private fun addHistoryEntry(title: String, subtitle: String, details: String, onClick: () -> Unit) {
        screenElements += UiElement.HistoryEntry(title, subtitle, details, onClick)
    }

    private fun addConfirmationDialog(
        title: String,
        message: String,
        dismissLabel: String,
        confirmLabel: String,
        onConfirm: () -> Unit
    ) {
        lateinit var dialog: UiElement.ConfirmDialog
        val dismiss: () -> Unit = { screenElements.remove(dialog); Unit }
        dialog = UiElement.ConfirmDialog(
            title, message, dismissLabel, confirmLabel, dismiss
        ) {
            dismiss()
            onConfirm()
        }
        screenElements += dialog
    }


    private fun addProgressElement(label: String, detailText: String, fraction: Float, cancellable: Boolean = false) {
        val cancel = if (cancellable) ({
            cancelRequested = true
            BenchmarkNative.cancelSingleCoreSuite()
            BenchmarkNative.cancelGpu()
            val current = screenElements.firstOrNull() as? UiElement.Progress
            if (current != null) screenElements[0] = current.copy(detail = "Cancelling…")
        }) else null
        val element = UiElement.Progress(label, detailText, fraction.coerceIn(0f, 1f), cancel)
        if (screenElements.firstOrNull() is UiElement.Progress) screenElements[0] = element
        else screenElements.add(0, element)
    }

    private fun showSettingsMenu() {
        baseLayout("Settings")
        addText("Benchmark preferences", 18f)
        addSlider("Cooldown between CPU subtests", cooldownSeconds, 0, 10, " s") { value ->
            cooldownSeconds = value
            getSharedPreferences("app_settings", MODE_PRIVATE).edit()
                .putInt("cpu_cooldown_seconds", value).apply()
        }
        addText("A longer rest interval allows the processor to recover between workloads.", 12f)
        addAction("Developer settings") { showDeveloperSettings() }
        addAction("About app") { showAboutSettings() }
        addAction("Phone information") { showPhoneInfoSettings() }
        addAction("Back to app", primary = true) { buildHome(homeSection) }
    }

    private fun showAboutSettings() {
        baseLayout("About app")
        addText("Insomniac", 24f)
        addText("A native Android CPU and memory benchmark.", 14f)
        addInfoLine("Developer", "Nightshot")
        addInfoLine("Version", "${BuildConfig.VERSION_NAME} · beta")
        addDivider()
        addText("Acknowledgements", 18f)
        addText("The Material 3 interface architecture and design direction were informed by StudyDroid by JeyKul. Insomniac uses an independent implementation and does not include copied StudyDroid source code.", 13f)
        addAction("Visit StudyDroid on GitHub") {
            runCatching { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("https://github.com/JeyKul/StudyDroid"))) }
        }
        addAction("Back to settings", primary = true) { showSettingsMenu() }
    }

    private fun showBuildInformation() {
        baseLayout("Build information")
        addText("Technical build metadata", 18f)
        addInfoLine("Application ID", BuildConfig.APPLICATION_ID)
        addInfoLine("Version code", BuildConfig.VERSION_CODE.toString())
        addInfoLine("Build type", BuildConfig.BUILD_TYPE)
        addInfoLine("Build date (UTC)", BuildConfig.BUILD_DATE_UTC)
        addInfoLine("Android Gradle Plugin", BuildConfig.ANDROID_GRADLE_PLUGIN_VERSION)
        addInfoLine("Gradle", BuildConfig.GRADLE_VERSION)
        addInfoLine("Kotlin", BuildConfig.KOTLIN_VERSION)
        addInfoLine("Jetpack Compose BOM", BuildConfig.COMPOSE_BOM_VERSION)
        addInfoLine("Android compile SDK", BuildConfig.COMPILE_SDK.toString())
        addInfoLine("Android minimum SDK", BuildConfig.MIN_SDK.toString())
        addInfoLine("Android target SDK", BuildConfig.TARGET_SDK.toString())
        addInfoLine("Java source / target", BuildConfig.JAVA_TARGET.toString())
        addInfoLine("Android NDK", BuildConfig.NDK_VERSION)
        addInfoLine("CMake", BuildConfig.CMAKE_VERSION)
        addInfoLine("Native language", "C++17")
        addAction("Back to developer settings", primary = true) { showDeveloperSettings() }
    }

    private fun showDeveloperSettings() {
        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        val possibleCpus = cpus.filter { it.possible }
        developerCpuIds = possibleCpus.map { it.id }
        baseLayout("Developer settings")
        addText("Single-core benchmark override", 19f)
        addText("Run the standard single-core workload suite while manually selecting the CPU to pin. Availability depends on kernel hotplug and cpuset policy.", 13f)
        val labels = possibleCpus.map { cpu ->
            val state = when {
                !cpu.onlineKnown -> "state unknown"
                !cpu.online -> "offline · may fail"
                !cpu.allowed -> "system restricted"
                else -> "online"
            }
            "CPU ${cpu.id} · ${cpu.tier} · $state"
        }.ifEmpty { listOf("No possible CPUs detected") }
        val preferred = strongestProfiledRunnableCpu()?.id
        val preferredIndex = possibleCpus.indexOfFirst { it.id == (developerCpuIds.getOrNull(developerCpuSelection) ?: preferred) }
        if (preferredIndex >= 0) developerCpuSelection = preferredIndex else developerCpuSelection = 0
        addChoice("Target CPU", labels, developerCpuSelection) { developerCpuSelection = it }
        addAction("Run single-core override", primary = true) {
            val cpuId = possibleCpus.getOrNull(developerCpuSelection)?.id
            if (cpuId == null) Toast.makeText(this, "No possible CPU is available", Toast.LENGTH_LONG).show()
            else startCpuBenchmark(includeMulti = false, includeSingle = true, overrideCpuId = cpuId)
        }
        addDivider()
        addText("Score Builder", 19f)
        addText("Collect individually measured workloads in any order and build a user-optimized result.", 13f)
        addAction("Open Score Builder", primary = true) { showScoreBuilder() }
        addAction("Build information") { showBuildInformation() }
        addAction("Back to settings") { showSettingsMenu() }
    }

    private fun addDivider() { screenElements += UiElement.Divider }

    private data class CpuFrequencies(
        val currentKHz: Long?,
        val minimumKHz: Long?,
        val maximumKHz: Long?
    )

    private fun readPositiveLong(path: String): Long? = try {
        File(path).readText().trim().toLongOrNull()?.takeIf { it > 0L }
    } catch (_: Exception) {
        null
    }

    private fun cpuFrequencies(cpuId: Int): CpuFrequencies {
        val cpuPath = "/sys/devices/system/cpu/cpu$cpuId/cpufreq"
        fun readFrom(base: String): CpuFrequencies {
            return CpuFrequencies(
                currentKHz = readPositiveLong("$base/scaling_cur_freq"),
                minimumKHz = readPositiveLong("$base/cpuinfo_min_freq")
                    ?: readPositiveLong("$base/scaling_min_freq"),
                maximumKHz = readPositiveLong("$base/cpuinfo_max_freq")
                    ?: readPositiveLong("$base/scaling_max_freq")
            )
        }
        val direct = readFrom(cpuPath)
        if (direct.currentKHz != null || direct.minimumKHz != null || direct.maximumKHz != null) return direct

        val policyRoot = File("/sys/devices/system/cpu/cpufreq")
        val policy = policyRoot.listFiles()?.firstOrNull { candidate ->
            if (!candidate.name.startsWith("policy")) return@firstOrNull false
            val related = try {
                (File(candidate, "related_cpus").takeIf { it.canRead() } ?: File(candidate, "affected_cpus"))
                    .readText().trim().split(Regex("\\s+")).mapNotNull { it.toIntOrNull() }
            } catch (_: Exception) {
                emptyList()
            }
            cpuId in related
        }
        return if (policy != null) readFrom(policy.absolutePath) else direct
    }

    private fun formatMHz(valueKHz: Long?): String = valueKHz?.let {
        String.format(Locale.US, "%.0f MHz", it / 1000.0)
    } ?: "Unavailable"

    private fun queryGpuInfo(): Pair<String, String> {
        var display: EGLDisplay = EGL14.EGL_NO_DISPLAY
        var surface: EGLSurface = EGL14.EGL_NO_SURFACE
        var context: EGLContext = EGL14.EGL_NO_CONTEXT
        var initialized = false
        try {
            display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
            if (display == EGL14.EGL_NO_DISPLAY) return "Unavailable" to ""
            val versions = IntArray(2)
            if (!EGL14.eglInitialize(display, versions, 0, versions, 1)) return "Unavailable" to ""
            initialized = true
            val configAttributes = intArrayOf(
                EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
                EGL14.EGL_RED_SIZE, 8,
                EGL14.EGL_GREEN_SIZE, 8,
                EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_NONE
            )
            val configs = arrayOfNulls<EGLConfig>(1)
            val configCount = IntArray(1)
            if (!EGL14.eglChooseConfig(display, configAttributes, 0, configs, 0, 1, configCount, 0) ||
                configCount[0] <= 0
            ) return "Unavailable" to ""
            val config = configs[0] ?: return "Unavailable" to ""
            surface = EGL14.eglCreatePbufferSurface(
                display, config, intArrayOf(EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE), 0
            )
            if (surface == EGL14.EGL_NO_SURFACE) return "Unavailable" to ""
            context = EGL14.eglCreateContext(
                display, config, EGL14.EGL_NO_CONTEXT,
                intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0
            )
            if (context == EGL14.EGL_NO_CONTEXT ||
                !EGL14.eglMakeCurrent(display, surface, surface, context)
            ) return "Unavailable" to ""

            val renderer = GLES20.glGetString(GLES20.GL_RENDERER).orEmpty().ifBlank { "Unknown renderer" }
            val vendor = GLES20.glGetString(GLES20.GL_VENDOR).orEmpty()
            val version = GLES20.glGetString(GLES20.GL_VERSION).orEmpty()
            return renderer to listOf(vendor, version).filter { it.isNotBlank() }.joinToString(" · ")
        } catch (_: Exception) {
            return "Unavailable" to ""
        } finally {
            if (display != EGL14.EGL_NO_DISPLAY && initialized) {
                EGL14.eglMakeCurrent(
                    display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT
                )
                if (surface != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, surface)
                if (context != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(display, context)
                EGL14.eglTerminate(display)
            }
        }
    }

    private fun readSystemProperty(name: String): String? = try {
        val process = Runtime.getRuntime().exec(arrayOf("/system/bin/getprop", name))
        val value = process.inputStream.bufferedReader().use { it.readText().trim() }
        if (process.waitFor() == 0) value.takeIf { it.isNotBlank() } else null
    } catch (_: Exception) {
        null
    }

    private fun showPhoneInfoSettings() {
        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        baseLayout("Phone Info")
        addText("Device", 18f)
        addInfoLine("Manufacturer", Build.MANUFACTURER)
        addInfoLine("Brand", Build.BRAND)
        addInfoLine("Model", Build.MODEL)
        addInfoLine("Device code", Build.DEVICE)
        addInfoLine("Product", Build.PRODUCT)
        addInfoLine("Board", Build.BOARD)
        addInfoLine("Hardware", Build.HARDWARE)

        addText("Processor", 18f)
        addInfoLine(
            "SoC manufacturer",
            currentSocManufacturer().ifBlank { readSystemProperty("ro.soc.manufacturer") ?: "Not exposed by this Android version / vendor build" }
        )
        val socModel = currentSocModel().ifBlank {
            readSystemProperty("ro.soc.model")
                ?: readSystemProperty("ro.board.platform")
                ?: readSystemProperty("ro.hardware")
                ?: "Not exposed by this Android version / vendor build"
        }
        addInfoLine("SoC model / platform", socModel)
        addInfoLine("Logical CPUs detected", cpus.size.toString())
        addText("Per-core frequency and availability", 14f)
        if (cpus.isEmpty()) {
            addText("CPU inventory is unavailable.", 12f, warning = true)
        } else {
            cpus.forEach { cpu ->
                val frequency = cpuFrequencies(cpu.id)
                val state = when {
                    !cpu.onlineKnown -> "online state unknown"
                    !cpu.online -> "offline"
                    !cpu.allowed -> "online · restricted"
                    else -> "online · app-runnable"
                }
                val tier = if (cpu.tier == "UNKNOWN" || cpu.tier == "UNCLASSIFIED") "" else " · ${cpu.tier}"
                addText(
                    "CPU ${cpu.id}$tier · $state\n" +
                        "Current ${formatMHz(frequency.currentKHz)} · " +
                        "Min ${formatMHz(frequency.minimumKHz)} · Max ${formatMHz(frequency.maximumKHz)}",
                    12f
                )
            }
        }

        addText("Graphics", 18f)
        val gpu = queryGpuInfo()
        addInfoLine("GPU renderer", gpu.first)
        if (gpu.second.isNotBlank()) addInfoLine("GPU vendor / OpenGL", gpu.second)

        addText("Memory", 18f)
        val memory = ActivityManager.MemoryInfo()
        try {
            (getSystemService(ACTIVITY_SERVICE) as ActivityManager).getMemoryInfo(memory)
            addInfoLine("Total RAM", formatBytes(memory.totalMem))
            addInfoLine("Available RAM", formatBytes(memory.availMem))
        } catch (_: Exception) {
            addInfoLine("RAM", "Unavailable")
        }

        addText("Software", 18f)
        addInfoLine("Android", "${Build.VERSION.RELEASE} · API ${Build.VERSION.SDK_INT}")
        addInfoLine("Supported ABIs", Build.SUPPORTED_ABIS.joinToString())
        addText(
            "Frequency values depend on vendor sysfs exposure. A missing value means Android did not expose a readable cpufreq entry for that core.",
            11f,
            null
        )
        addAction("REFRESH PHONE INFO") { showPhoneInfoSettings() }
        addAction("BACK TO SETTINGS") { showSettingsMenu() }
    }

    private fun startupScreen(message: String, completed: Int, total: Int) {
        baseLayout("Preparing Insomniac")
        addText("Optimizing for this device", 19f)
        addProgressElement(message, "Calibrating processor performance", completed.toFloat() / total.coerceAtLeast(1), false)
    }

    private fun updateStartupProgress(
        message: String,
        completed: Int,
        total: Int,
        @Suppress("UNUSED_PARAMETER") detailMessage: String? = null
    ) {
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            addProgressElement(message, "Preparing the benchmark for this device", completed.toFloat() / total.coerceAtLeast(1), false)
        }
    }

    private fun profileOrder(cpusToProfile: List<Cpu>): List<Cpu> {
        if (cpusToProfile.size <= 2) return cpusToProfile
        // Interleave known performance/cluster groups so one class is not always
        // measured first or last during a gradual temperature or governor drift.
        val groups = cpusToProfile.groupBy { cpu ->
            when {
                cpu.capacity > 0 -> "capacity:${cpu.capacity}"
                cpu.clusterId >= 0 -> "cluster:${cpu.clusterId}"
                else -> "cpu:${cpu.id}"
            }
        }.values.map { it.sortedBy { cpu -> cpu.id }.toMutableList() }
        if (groups.size <= 1) return cpusToProfile
        val result = mutableListOf<Cpu>()
        while (groups.any { it.isNotEmpty() }) {
            groups.forEach { group -> if (group.isNotEmpty()) result += group.removeAt(0) }
        }
        return result
    }

    private fun runStartupTopologyCalibration() {
        val generation = ++startupGeneration
        val initial = try { readCpuInventory() } catch (_: Exception) { emptyList() }
        startupScreen("Preparing processor performance profile…", 0, initial.size)
        startupCalibrating = true
        executor.execute {
            val beforePrebench = try { readCpuInventory() } catch (_: Exception) { emptyList() }
            updateStartupProgress(
                "Preparing processor cores…", 0, beforePrebench.size,
                "One worker per CPU in /sys/devices/system/cpu/present · simultaneous load"
            )
            val summary = runSimultaneousCpuPrebench()
            val inventory = try { readCpuInventory() } catch (_: Exception) { beforePrebench }
            updateStartupProgress(
                "Device performance profile ready", summary.profiledCount,
                summary.possibleCpuCount,
                "${summary.profiledCount}/${summary.possibleCpuCount} individually pinned · " +
                    "${summary.workerCount} workers · ${summary.activationMs} ms activation · ${summary.cpuListSource} list"
            )
            val classified = classifyCpus(inventory)
            updateSingleCoreTargetFromPrebench(inventory)
            runOnUiThread {
                if (generation == startupGeneration) startupCalibrating = false
                if (generation != startupGeneration || isFinishing || isDestroyed) return@runOnUiThread
                cpus = classified
                buildHome(HomeSection.CPU)
            }
        }
    }

    private fun refreshCpuTopology() {
        if (running) return
        val generation = ++startupGeneration
        val inventory = try { readCpuInventory() } catch (_: Exception) { emptyList() }
        startupScreen("Refreshing device performance profile…", 0, inventory.size)
        startupCalibrating = true
        executor.execute {
            updateStartupProgress(
                "Preparing processor cores…", 0, inventory.size,
                "One worker per CPU in /sys/devices/system/cpu/present · simultaneous load"
            )
            val summary = runSimultaneousCpuPrebench()
            val fresh = try { readCpuInventory() } catch (_: Exception) { inventory }
            updateStartupProgress(
                "Device performance profile ready", summary.profiledCount,
                summary.possibleCpuCount,
                "${summary.profiledCount}/${summary.possibleCpuCount} individually pinned · " +
                    "${summary.workerCount} workers · ${summary.activationMs} ms activation · ${summary.cpuListSource} list"
            )
            val classified = classifyCpus(fresh)
            updateSingleCoreTargetFromPrebench(fresh)
            runOnUiThread {
                if (generation == startupGeneration) startupCalibrating = false
                if (generation != startupGeneration || isFinishing || isDestroyed) return@runOnUiThread
                cpus = classified
                buildHome(homeSection)
            }
        }
    }

    private fun runSimultaneousCpuPrebench(): PrebenchSummary {
        return try {
            val response = JSONObject(BenchmarkNative.profileAllPossibleCores(60, 160, 3, 2500))
            val profiles = response.optJSONArray("profiles") ?: JSONArray()
            val measuredProfiles = linkedMapOf<Int, CoreProfile>()
            for (index in 0 until profiles.length()) {
                val item = profiles.optJSONObject(index) ?: continue
                val cpuId = item.optInt("id", -1)
                if (cpuId < 0) continue
                val valid = item.optBoolean("ok", false) &&
                    item.optBoolean("affinityApplied", false) &&
                    item.optBoolean("affinityRestored", false) &&
                    item.optInt("executionCpuStart", -1) == cpuId &&
                    item.optInt("executionCpuEnd", -1) == cpuId
                val compiler = item.optDouble("throughputCompiler", 0.0)
                val aes = item.optDouble("throughputAes", 0.0)
                val sgemm = item.optDouble("throughputSgemm", 0.0)
                val busy = item.optDouble("cpuBusyPercent", 0.0)
                if (!valid || compiler <= 0.0 || aes <= 0.0 || sgemm <= 0.0 || busy < 85.0) continue
                measuredProfiles[cpuId] = CoreProfile(
                    compiler, aes, sgemm, busy, System.currentTimeMillis()
                )
            }
            synchronized(coreProfiles) {
                coreProfiles.clear()
                coreProfiles.putAll(measuredProfiles)
            }
            val profiledCount = measuredProfiles.size
            PrebenchSummary(
                possibleCpuCount = response.optInt("possibleCpuCount", profiles.length()),
                workerCount = response.optInt("workerCount", profiles.length()),
                profiledCount = profiledCount,
                activationMs = response.optInt("activationMs", 0),
                cpuListSource = response.optString("cpuListSource", "unknown")
            )
        } catch (_: Exception) {
            synchronized(coreProfiles) { coreProfiles.clear() }
            PrebenchSummary(0, 0, 0, 0, "unavailable")
        }
    }

    private fun addNavigationTabs(selected: HomeSection) {
        screenElements += UiElement.Tabs(selected.name) { tab -> buildHome(HomeSection.valueOf(tab)) }
    }

    private fun buildHome(section: HomeSection = HomeSection.CPU) {
        homeSection = section
        val title = when (section) {
            HomeSection.CPU -> "CPU benchmark"
            HomeSection.GPU -> "GPU benchmark"
            HomeSection.MEMORY -> "Memory benchmark"
        }
        baseLayout(title, withSettings = true)
        addNavigationTabs(section)
        when (section) {
            HomeSection.CPU -> buildCpuHome()
            HomeSection.GPU -> buildGpuHome()
            HomeSection.MEMORY -> buildMemoryHome()
        }
    }

    private fun gpuApiName(api: Int = gpuApi) = when (api) {
        BenchmarkNative.GPU_API_OPENGL -> "OpenGL ES"
        BenchmarkNative.GPU_API_GL3 -> "OpenGL ES 3.0"
        else -> "Vulkan"
    }

    private fun buildGpuHome() {
        addText("Six GPU tests · Vulkan or OpenGL ES", 20f)
        addText("Geometry, texture & fill, shader math, compute, memory bandwidth and the Sakura scene: a cherry tree in spring with grass, blossoms, falling petals, shadows, a reflecting pond, sun shafts and bloom. Everything renders offscreen, so the display and vsync do not limit the result. About a minute.", 13f)
        addChoice("Graphics API", listOf("Vulkan", "OpenGL ES", "OpenGL ES 3.0 · 5 tests"), gpuApi) { picked ->
            if (picked != gpuApi) {
                gpuApi = picked
                getSharedPreferences("app_settings", MODE_PRIVATE).edit().putInt("gpu_api", picked).apply()
                buildHome(HomeSection.GPU)
            }
        }
        addText(if (gpuApi == BenchmarkNative.GPU_API_GL3)
            "For GPUs without OpenGL ES 3.1. Same tests and shaders, but no compute shaders: the compute test is skipped and the score (five tests) is listed separately."
        else "Vulkan and OpenGL ES run the same tests and shaders and are scored against the same reference, so their scores compare directly.", 12f)
        BenchmarkNative.setGpuApi(gpuApi)
        val info = try { JSONObject(BenchmarkNative.getGpuInfo()) } catch (_: Exception) { JSONObject() }
        val devices = info.optJSONArray("devices")
        val device = devices?.optJSONObject(info.optInt("defaultDevice", 0))
        val chosen = getSharedPreferences("app_settings", MODE_PRIVATE).contains("gpu_api")
        if ((!info.optBoolean("ok", false) || device == null) && !chosen && gpuApi != BenchmarkNative.GPU_API_GL3) {
            // Nothing picked yet and this API is missing: fall back to the next one
            // (Vulkan -> OpenGL ES -> OpenGL ES 3.0) without saving the choice.
            gpuApi = if (gpuApi == BenchmarkNative.GPU_API_VULKAN) BenchmarkNative.GPU_API_OPENGL else BenchmarkNative.GPU_API_GL3
            buildHome(HomeSection.GPU)
            return
        }
        if (!info.optBoolean("ok", false) || device == null) {
            addText("${gpuApiName()} is not available on this device: ${info.optString("error", "no GPU found")}", 13f, warning = true)
            return
        }
        addInfoLine("GPU", device.optString("name"))
        // Mesa reports a short "Mesa x.y"; Qualcomm/ARM put whole build logs in driverInfo.
        val driverInfo = device.optString("driverInfo")
        addInfoLine("Driver", if (driverInfo.isNotBlank() && driverInfo.length <= 40) driverInfo else device.optString("driverName"))
        addInfoLine(gpuApiName(), device.optString("apiVersion"))
        addAction("Run GPU benchmark", primary = true) { startGpuBenchmark() }
        addAction("Watch the scene") {
            startActivity(android.content.Intent(this, GpuSceneActivity::class.java).putExtra(GpuSceneActivity.EXTRA_API, gpuApi))
        }
        addText("Watch mode flies once through the Sakura scene on screen with a live fps counter. It is limited by the display and is not scored.", 12f)
    }

    private class GpuRow(val name: String, val unit: String, val throughput: Double, val score: Double, val ok: Boolean, val error: String,
                         val unsupported: Boolean = false)

    // Same sequence as the desktop front ends (frontend/insomniac_gpu_frontend.hpp).
    private fun startGpuBenchmark() {
        if (running) return
        running = true
        cancelRequested = false
        val api = gpuApi
        BenchmarkNative.setGpuApi(api)
        baseLayout("GPU benchmark · ${gpuApiName(api)}")
        val count = BenchmarkNative.getGpuTestCount()
        val names = (0 until count).map { BenchmarkNative.getGpuTestName(it) }
        val weights = (0 until count).map { if (it == count - 1) GPU_WARMUP_MS + GPU_DURATION_MS else GPU_TEST_WARMUP_MS + GPU_TEST_DURATION_MS }
        val total = weights.sum() + (count - 1) * GPU_REST_MS
        val current = java.util.concurrent.atomic.AtomicInteger(0)
        val done = java.util.concurrent.atomic.AtomicInteger(0)
        val resting = java.util.concurrent.atomic.AtomicBoolean(false)
        addProgressElement(names[0], "Loading…", 0f, cancellable = true)
        val poller = Thread {
            while (running) {
                val t = current.get()
                val rest = resting.get()
                val fraction = (done.get() + if (rest) 0f else weights[t] * BenchmarkNative.getGpuProgress() / 1000f) / total
                runOnUiThread {
                    if (running && screenElements.firstOrNull() is UiElement.Progress && !cancelRequested)
                        addProgressElement(if (rest) "Resting between tests" else names[t],
                            "Test ${t + 1} of $count", fraction, cancellable = true)
                }
                try { Thread.sleep(200) } catch (_: InterruptedException) { break }
            }
        }
        poller.start()
        executor.execute {
            val rows = mutableListOf<GpuRow>()
            var device = ""
            var cancelled = false
            for (t in 0 until count) {
                if (t > 0) {
                    resting.set(true)
                    var left = GPU_REST_MS
                    while (left > 0 && !cancelRequested) { Thread.sleep(100); left -= 100 }
                    done.addAndGet(GPU_REST_MS)
                    resting.set(false)
                }
                if (cancelRequested) { cancelled = true; break }
                current.set(t)
                val scene = t == count - 1
                val raw = try {
                    BenchmarkNative.runGpuTest(t, if (scene) GPU_WARMUP_MS else GPU_TEST_WARMUP_MS, if (scene) GPU_DURATION_MS else GPU_TEST_DURATION_MS)
                } catch (e: Throwable) {
                    "{\"ok\":false,\"error\":\"${e.message}\"}"
                }
                done.addAndGet(weights[t])
                val r = try { JSONObject(raw) } catch (_: Exception) { JSONObject() }
                android.util.Log.i("InsomniacGpu", "test $t: $raw")
                if (r.optString("error") == "cancelled") { cancelled = true; break }
                if (device.isEmpty()) device = r.optJSONObject("device")?.optString("name") ?: ""
                val ok = r.optBoolean("ok", false)
                val tp = r.optDouble("throughput", 0.0)
                rows += GpuRow(names[t], BenchmarkNative.getGpuTestUnit(t), tp, if (ok) BenchmarkNative.gpuScore(t, tp) else 0.0, ok,
                    r.optString("error"), unsupported = r.optBoolean("unsupported", false))
            }
            running = false
            poller.interrupt()
            runOnUiThread {
                showGpuResult(rows, device, cancelled, api)
            }
        }
    }

    private fun formatGpuThroughput(value: Double, unit: String): String {
        var v = value
        var p = 0
        val prefixes = listOf("", "K", "M", "G", "T")
        if (unit != "frames/s") while (v >= 1000.0 && p < 4) { v /= 1000.0; p++ }
        val number = String.format(Locale.ROOT, if (v >= 100) "%.0f" else if (v >= 10) "%.1f" else "%.2f", v)
        return if (unit == "bytes/s") "$number ${prefixes[p]}B/s" else if (p == 0) "$number $unit" else "$number ${prefixes[p]} $unit"
    }

    private fun showGpuResult(rows: List<GpuRow>, device: String, cancelled: Boolean, api: Int) {
        baseLayout("GPU benchmark results")
        if (cancelled || rows.isEmpty()) {
            addText(if (cancelled) "Benchmark cancelled" else "GPU benchmark failed", 16f, warning = true)
            addAction("Back", primary = true) { buildHome(HomeSection.GPU) }
            return
        }
        // Tests the API cannot run (compute on ES 3.0) are shown but not scored.
        val scored = rows.filter { !it.unsupported }
        val total = gpuGeomean(scored.map { it.score })
        val scoreVersion = BenchmarkNative.getGpuScoreVersion()
        // Same score cards as the CPU results: one lane, tests grouped by what they stress.
        val groups = listOf("Graphics" to listOf(0, 1, 2), "Compute & memory" to listOf(3, 4), "Sakura scene" to listOf(5))
        val categories = groups.mapNotNull { (name, ids) ->
            val members = ids.mapNotNull { rows.getOrNull(it) }
            if (members.isEmpty()) return@mapNotNull null
            UiScoreCategory(
                name = name,
                score = gpuGeomean(members.filter { !it.unsupported }.map { it.score })?.let(::formatScore) ?: "—",
                workloads = members.map { row ->
                    UiWorkloadResult(
                        name = row.name,
                        score = if (row.ok && row.score > 0.0) formatScore(row.score) else "—",
                        throughput = when {
                            row.ok -> formatGpuThroughput(row.throughput, row.unit)
                            row.unsupported -> "not supported on ${gpuApiName(api)}"
                            else -> "failed: ${row.error}"
                        },
                        valid = row.ok
                    )
                }
            )
        }
        val lane = UiScoreLane(
            label = "GPU · ${gpuApiName(api)}",
            isMulti = true,
            score = total?.let(::formatScore) ?: "—",
            categories = categories,
            subtitle = device
        )
        val failed = scored.count { !it.ok }
        screenElements += UiElement.CpuResults(
            listOf(lane), scoreBuilder = false, developerOverride = false,
            notice = if (failed > 0) "$failed test(s) failed and the GPU score is incomplete." else null
        )
        addText("1000 = Galaxy S24 Ultra on every test · score version $scoreVersion", 12f)
        if (total != null) addResultActions(ResultFile.Result(
                kind = "gpu",
                scoreVersion = scoreVersion,
                api = when (api) { BenchmarkNative.GPU_API_OPENGL -> "opengl"; BenchmarkNative.GPU_API_GL3 -> "opengl3"; else -> "vulkan" },
                scores = listOf("gpu" to total),
                tests = rows.mapIndexedNotNull { i, r ->
                    if (r.unsupported) null else ResultFile.Test("gpu", i, r.name, r.unit, r.throughput, r.score, r.ok)
                },
                settings = emptyList(),
                gpuName = device
            ))
        addAction("Run again") { startGpuBenchmark() }
        addAction("Back") { buildHome(HomeSection.GPU) }
    }

    private fun gpuGeomean(scores: List<Double>): Double? =
        if (scores.isNotEmpty() && scores.all { it > 0.0 }) kotlin.math.exp(scores.sumOf { kotlin.math.ln(it) } / scores.size) else null

    // "Send to Telegram" + "Share" for a result file.
    private fun addResultActions(result: ResultFile.Result, shareLabel: String = "Share result file") {
        addAction("Send to Telegram", primary = true) { sendResultToTelegram(result) }
        addAction(shareLabel) { shareResult(result) }
    }

    // The first time, open the bot chat so it can be started; afterwards the
    // file goes straight to Telegram, where the bot heads the chat list.
    private fun sendResultToTelegram(result: ResultFile.Result) {
        val apps = ResultFile.telegramApps(this)
        val prefs = getSharedPreferences("app_settings", MODE_PRIVATE)
        if (apps.isEmpty()) {
            Toast.makeText(this, "Telegram is not installed. Opening the bot page; use Share to send the file.", Toast.LENGTH_LONG).show()
            ResultFile.openBot(this)
            return
        }
        if (!prefs.getBoolean("telegram_bot_opened", false)) {
            prefs.edit().putBoolean("telegram_bot_opened", true).apply()
            Toast.makeText(this, "Tap Start in the bot chat, then come back and tap Send to Telegram again.", Toast.LENGTH_LONG).show()
            ResultFile.openBot(this)
            return
        }
        shareResult(result) { file ->
            Toast.makeText(this, "Pick \"Insomniac results\" (@${ResultFile.BOT_USERNAME})", Toast.LENGTH_LONG).show()
            ResultFile.sendToTelegram(this, file, apps)
        }
    }

    // Build the result file off the UI thread (engine proof + key attestation), then open the share sheet.
    private fun shareResult(result: ResultFile.Result, deliver: ((java.io.File) -> Unit)? = null) {
        Toast.makeText(this, "Preparing the result file…", Toast.LENGTH_SHORT).show()
        executor.execute {
            val file = try { ResultFile.write(this, result) } catch (e: Exception) {
                runOnUiThread { Toast.makeText(this, "Could not write the result file: ${e.message}", Toast.LENGTH_LONG).show() }
                return@execute
            }
            runOnUiThread { if (deliver != null) deliver(file) else ResultFile.share(this, file) }
        }
    }

    private fun cpuResultFile(results: List<CpuResult>, optimized: Boolean = false): ResultFile.Result? {
        if (results.any { it.scoreVersion != Baseline.VERSION }) return null  // older scale: not comparable
        val multi = results.filter { it.mode == "MULTI" }
        val single = results.filter { it.mode == "SINGLE" }
        val multiScore = if (multi.isNotEmpty()) cpuScore(multi) ?: return null else 0.0
        val singleScore = if (single.isNotEmpty()) cpuScore(single) ?: return null else 0.0
        return ResultFile.Result(
            kind = "cpu",
            scoreVersion = Baseline.VERSION,
            api = null,
            scores = listOf("single" to singleScore, "multi" to multiScore),
            tests = (multi + single).map { r ->
                ResultFile.Test(
                    phase = if (r.isMulti) "multi" else "single",
                    id = r.workloadId,
                    name = r.name,
                    unit = ResultFile.cpuUnit(r.workloadId),
                    throughput = r.throughput,
                    score = (r.storedScore ?: Baseline.score(this, r.workloadId, r.throughput)) ?: 0.0,
                    valid = r.valid
                )
            },
            settings = if (optimized) listOf("restDelaySeconds" to scoreBuilderDelaySeconds.toDouble())
                       else listOf("cooldownSeconds" to cooldownSeconds.toDouble()),
            mode = if (optimized) "optimized" else "standard"
        )
    }

    // Memory results: every measurement of the run, plus summary values the
    // bot recomputes from them (STREAM kernels, cache peak, latency ends).
    private fun memoryResultFile(results: List<MemoryResult>): ResultFile.Result? {
        val valid = results.filter { it.valid }
        if (valid.isEmpty()) return null
        val mode = if (valid.any { it.mode == "MULTI" && it.category != "LATENCY" }) "multi" else "single"
        val scores = mutableListOf<Pair<String, Double>>()
        valid.filter { it.category == "STREAM" }.forEach { scores += "stream${it.kernel.lowercase().replaceFirstChar { c -> c.uppercase() }}" to it.throughputBytesPerSec }
        valid.filter { it.category == "CACHE" }.maxOfOrNull { it.throughputBytesPerSec }?.let { scores += "cachePeak" to it }
        val latency = valid.filter { it.category == "LATENCY" && (it.latencyNs ?: 0.0) > 0.0 }.sortedBy { it.arrayBytes }
        if (latency.isNotEmpty()) {
            scores += "latencySmallestNs" to latency.first().latencyNs!!
            scores += "latencyLargestNs" to latency.last().latencyNs!!
        }
        return ResultFile.Result(
            kind = "memory",
            scoreVersion = "MEM-TB-6.3",
            api = null,
            scores = scores,
            tests = valid.mapIndexed { i, r ->
                val latencyRow = r.category == "LATENCY"
                ResultFile.Test(
                    phase = if (latencyRow || r.mode == "SINGLE") "single" else "multi",
                    id = i,
                    name = "${r.category} ${r.kernel}",
                    unit = if (latencyRow) "ns" else "bytes/s",
                    throughput = if (latencyRow) r.latencyNs ?: 0.0 else r.throughputBytesPerSec,
                    score = 0.0,
                    valid = true,
                    extra = listOf(
                        "category" to r.category, "kernel" to r.kernel, "arrayBytes" to r.arrayBytes,
                        "workingSetBytes" to r.totalWorkingSetBytes, "threads" to r.threadsUsed,
                        "perThreadArrays" to r.perThreadArrays
                    )
                )
            },
            settings = listOf("threads" to (valid.maxOfOrNull { it.threadsUsed } ?: 1).toDouble()),
            mode = mode
        )
    }

    private fun buildCpuHome() {
        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        addText("Ten real-world CPU workloads", 20f)
        addText("Measure single-core and multi-core performance with a consistent reference scale.", 13f)
        addChoice("Benchmark mode", listOf("Single Core + Multi Core", "Multi Core only"), cpuRunModeIndex) { cpuRunModeIndex = it }
        val autoTarget = automaticSingleCoreCpu(cpus.filter { it.possible }.map { it.id }.toSet())
        if (autoTarget != null) {
            val tier = prebenchSnapshot.firstOrNull { it.id == autoTarget }?.tier
                ?: cpus.firstOrNull { it.id == autoTarget }?.tier ?: "UNCLASSIFIED"
            addText("Single-core target: CPU $autoTarget · $tier · chosen from the startup profile", 12f)
        }
        addAction("Run CPU benchmark", primary = true) {
            if (cpuRunModeIndex == 1) startCpuBenchmark(includeMulti = true, includeSingle = false)
            else startCpuBenchmark(includeMulti = true, includeSingle = true)
        }
        addAction("Benchmark history") { showHistory() }
    }

    private fun readCpuInventory(): List<Cpu> {
        val data = JSONObject(BenchmarkNative.getCpuInfo())
        inventoryAffinityKnown = data.optBoolean("affinityKnown", true)
        val array = data.optJSONArray("cpus") ?: JSONArray()
        val found = mutableListOf<Cpu>()
        for (i in 0 until array.length()) {
            val item = array.optJSONObject(i) ?: continue
            val id = item.optInt("id", -1)
            if (id < 0) continue
            found += Cpu(
                id = id,
                present = item.optBoolean("present", false),
                presenceKnown = item.optBoolean("presenceKnown", false),
                possibleFallback = item.optBoolean("possibleFallback", false),
                possible = item.optBoolean("possible", false),
                online = item.optBoolean("online", false),
                onlineKnown = item.optBoolean("onlineKnown", false),
                allowed = item.optBoolean("allowed", false),
                affinityKnown = inventoryAffinityKnown,
                capacity = item.optLong("capacity", -1L),
                clusterId = item.optLong("clusterId", -1L)
            )
        }
        return found.distinctBy { it.id }.sortedBy { it.id }
    }

    private fun detectCpus(): List<Cpu> = classifyCpus(readCpuInventory())

    private fun profileCpu(cpuId: Int): CoreProfile? {
        fun invalidateProfile(): CoreProfile? {
            synchronized(coreProfiles) { coreProfiles.remove(cpuId) }
            return null
        }
        return try {
            val data = JSONObject(BenchmarkNative.profileCore(cpuId, 60, 160, 3))
            if (!data.optBoolean("ok", false) ||
                !data.optBoolean("affinityRestored", false) ||
                data.optInt("executionCpuStart", -1) != cpuId ||
                data.optInt("executionCpuEnd", -1) != cpuId
            ) return invalidateProfile()
            val compiler = data.optDouble("throughputCompiler", 0.0)
            val aes = data.optDouble("throughputAes", 0.0)
            val sgemm = data.optDouble("throughputSgemm", 0.0)
            val busy = data.optDouble("cpuBusyPercent", 0.0)
            if (compiler <= 0.0 || aes <= 0.0 || sgemm <= 0.0 || busy < 85.0)
                return invalidateProfile()
            CoreProfile(compiler, aes, sgemm, busy, System.currentTimeMillis()).also { profile ->
                synchronized(coreProfiles) { coreProfiles[cpuId] = profile }
            }
        } catch (_: Exception) {
            invalidateProfile()
        }
    }

    private fun median(values: List<Double>): Double {
        if (values.isEmpty()) return 0.0
        val sorted = values.sorted()
        val middle = sorted.size / 2
        return if (sorted.size % 2 == 0) (sorted[middle - 1] + sorted[middle]) / 2.0 else sorted[middle]
    }

    private fun splitCpuGroups(
        sorted: List<Cpu>,
        metric: (Cpu) -> Double,
        minimumGap: Double
    ): MutableList<MutableList<Cpu>> {
        val groups = mutableListOf<MutableList<Cpu>>()
        for (cpu in sorted) {
            val current = groups.lastOrNull()
            if (current == null) {
                groups += mutableListOf(cpu)
            } else {
                val priorMetric = current.map(metric).average()
                val value = metric(cpu)
                if (priorMetric > 0.0 && value / priorMetric - 1.0 >= minimumGap) groups += mutableListOf(cpu)
                else current += cpu
            }
        }
        return groups
    }

    private fun classifyCpus(inventory: List<Cpu>): List<Cpu> {
        val profiles = synchronized(coreProfiles) { coreProfiles.toMap() }
        val measured = inventory.filter { it.runnable && profiles.containsKey(it.id) }
        if (measured.isEmpty()) return inventory
        val referenceCpus = measured.filter { it.runnable }.ifEmpty { measured }
        val medians = listOf(
            median(referenceCpus.map { profiles.getValue(it.id).compiler }),
            median(referenceCpus.map { profiles.getValue(it.id).aes }),
            median(referenceCpus.map { profiles.getValue(it.id).sgemm })
        )

        val withScores = inventory.map { cpu ->
            // Only a profile from this inventory refresh may score an online,
            // app-runnable CPU. A previously measured CPU that is now offline
            // or restricted must not retain a stale performance index.
            val profile = profiles[cpu.id].takeIf { cpu.runnable }
            val index = if (profile == null) null else {
                val ratios = listOf(profile.compiler, profile.aes, profile.sgemm)
                    .zip(medians)
                    .mapNotNull { (value, reference) ->
                        if (value > 0.0 && reference > 0.0) value / reference else null
                    }
                if (ratios.size != 3) null else exp(ratios.map { ln(it) }.average())
            }
            cpu.copy(performanceIndex = index)
        }

        val profiled = withScores.filter { it.runnable && it.performanceIndex != null }
            .sortedBy { it.performanceIndex }
        if (profiled.isEmpty()) return withScores

        // A 18% sustained gap is required before assigning separate tiers.
        // Intermediate spread is deliberately UNCLASSIFIED, not falsely UNIFORM.
        val scoreGroups = splitCpuGroups(profiled, { it.performanceIndex ?: 0.0 }, 0.18)
        val capacityCandidates = profiled.filter { it.capacity > 0 }
        val capacityGroups = if (capacityCandidates.size >= 2) {
            splitCpuGroups(capacityCandidates.sortedBy { it.capacity.toDouble() }, { it.capacity.toDouble() }, 0.08)
        } else mutableListOf()

        // Keep all candidate clusters initially, then merge the closest ones
        // only if the measured split produced more than the three tiers we
        // expose. This prevents a noisy four-plus-way split from becoming
        // completely unclassified.
        var chosenGroups = if (scoreGroups.size >= 2) scoreGroups.toMutableList() else mutableListOf()

        // CPU-capacity groups can reveal a third cluster that a conservative
        // measured split merged with an adjacent tier. Accept that refinement
        // only when the actual workload index independently separates every
        // capacity group by at least 10%; capacity numbers alone never create
        // a performance tier.
        if (capacityGroups.size in 2..3) {
            val measuredCenters = capacityGroups.map { group ->
                group.mapNotNull { it.performanceIndex }.average()
            }
            val orderedCenters = measuredCenters.sorted()
            val capacitySeparationConfirmed = orderedCenters.size == capacityGroups.size &&
                orderedCenters.all { it.isFinite() && it > 0.0 } &&
                orderedCenters.zipWithNext().all { (low, high) -> high / low >= 1.10 }
            val addsAConfirmedTier = chosenGroups.isEmpty() ||
                (capacityGroups.size > chosenGroups.size && capacitySeparationConfirmed)
            if (capacitySeparationConfirmed && addsAConfirmedTier) {
                chosenGroups = capacityGroups.map { it.toMutableList() }.toMutableList()
            }
        }

        while (chosenGroups.size > 3) {
            var mergeAt = 0
            var smallestGap = Double.MAX_VALUE
            for (i in 0 until chosenGroups.lastIndex) {
                val left = chosenGroups[i].mapNotNull { it.performanceIndex }.average()
                val right = chosenGroups[i + 1].mapNotNull { it.performanceIndex }.average()
                val gap = if (left > 0.0) right / left - 1.0 else Double.MAX_VALUE
                if (gap < smallestGap) { smallestGap = gap; mergeAt = i }
            }
            chosenGroups[mergeAt].addAll(chosenGroups[mergeAt + 1])
            chosenGroups.removeAt(mergeAt + 1)
        }

        val indexByCpu = mutableMapOf<Int, Pair<String, String>>()
        if (chosenGroups.size in 2..3) {
            // Groups are sorted from lowest to highest measured per-core
            // throughput. Two-level devices map to LITTLE/BIG; a third,
            // distinctly faster group is PRIME rather than MEDIUM.
            val names = if (chosenGroups.size == 2) listOf("LITTLE", "BIG")
                        else listOf("LITTLE", "BIG", "PRIME")
            chosenGroups.sortBy { group -> group.mapNotNull { it.performanceIndex }.average() }
            chosenGroups.forEachIndexed { index, group ->
                val center = group.mapNotNull { it.performanceIndex }.average()
                val lowerCenter = chosenGroups.getOrNull(index - 1)
                    ?.mapNotNull { it.performanceIndex }?.average()
                val upperCenter = chosenGroups.getOrNull(index + 1)
                    ?.mapNotNull { it.performanceIndex }?.average()
                val lowerGap = if (lowerCenter != null && lowerCenter > 0.0) center / lowerCenter else 1.0
                val upperGap = if (upperCenter != null && center > 0.0) upperCenter / center else 1.0
                val adjacentSeparations = buildList {
                    if (lowerCenter != null) add(lowerGap)
                    if (upperCenter != null) add(upperGap)
                }
                val weakestSeparation = adjacentSeparations.minOrNull() ?: 1.0
                val confidence = if (weakestSeparation >= 1.35) "HIGH" else "MEDIUM"
                group.forEach { indexByCpu[it.id] = names[index] to confidence }
            }
        }

        val minIndex = profiled.minOf { it.performanceIndex ?: 1.0 }
        val maxIndex = profiled.maxOf { it.performanceIndex ?: 1.0 }
        val relativeSpread = if (minIndex > 0.0) maxIndex / minIndex else Double.POSITIVE_INFINITY
        val capacityUniform = capacityGroups.size <= 1
        val trulyUniform = profiled.size >= 2 && chosenGroups.isEmpty() &&
            relativeSpread <= 1.08 && capacityUniform

        val capacityTier = chosenGroups.flatMapIndexed { index, group ->
            group.mapNotNull { it.capacity.takeIf { value -> value > 0 }?.let { value -> value to index } }
        }
        val clusterTier = chosenGroups.flatMapIndexed { index, group ->
            group.mapNotNull { it.clusterId.takeIf { value -> value >= 0 }?.let { value -> value to index } }
        }.groupBy({ it.first }, { it.second })
            .filterValues { it.distinct().size == 1 }
            .mapValues { (_, tiers) -> tiers.first() }

        return withScores.map { cpu ->
            val direct = indexByCpu[cpu.id]
            val nearestCapacity = if (cpu.capacity > 0 && capacityTier.isNotEmpty())
                capacityTier.minByOrNull { kotlin.math.abs(it.first - cpu.capacity) } else null
            val capacityMatches = nearestCapacity?.let { (knownCapacity, _) ->
                val scale = maxOf(knownCapacity, cpu.capacity).toDouble().coerceAtLeast(1.0)
                kotlin.math.abs(knownCapacity - cpu.capacity).toDouble() / scale <= 0.08
            } == true
            val inheritedIndex = if (direct == null && capacityMatches) nearestCapacity?.second
                else if (direct == null && cpu.clusterId >= 0) clusterTier[cpu.clusterId]
                else null
            val inherited = inheritedIndex?.let { groupIndex ->
                val tierName = if (chosenGroups.size == 2) listOf("LITTLE", "BIG").getOrNull(groupIndex)
                    else listOf("LITTLE", "BIG", "PRIME").getOrNull(groupIndex)
                tierName?.let { it to "LOW" }
            }
            val label = direct ?: inherited
            when {
                label != null -> cpu.copy(tier = label.first, tierConfidence = label.second)
                !cpu.online -> cpu.copy(tier = "OFFLINE", tierConfidence = "LOW")
                cpu.online && !cpu.allowed -> cpu.copy(tier = "UNPROFILED", tierConfidence = "LOW")
                cpu.performanceIndex == null -> cpu.copy(tier = "UNCLASSIFIED", tierConfidence = "LOW")
                trulyUniform -> cpu.copy(tier = "UNIFORM", tierConfidence = "MEDIUM")
                else -> cpu.copy(tier = "UNCLASSIFIED", tierConfidence = "LOW")
            }
        }
    }

    private fun strongestProfiledRunnableCpu(): Cpu? = cpus
        .filter { it.runnable && it.performanceIndex != null && it.performanceIndex > 0.0 }
        .maxByOrNull { it.performanceIndex ?: 0.0 }

    private fun buildMemoryHome() {
        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        val runnableCpus = cpus.filter { it.runnable }
        memoryCpuIds = runnableCpus.map { it.id }
        addText("Memory hierarchy and bandwidth", 20f)
        addText("Measure cache working sets and large-array memory throughput. Memory results are independent of CPU scores.", 13f)
        addChoice("Execution mode", listOf("All accessible CPUs · multi-core", "One selected CPU · single-core"), memoryScopeSelection) { memoryScopeSelection = it }
        val cpuOptions = runnableCpus.map { "CPU ${it.id} · ${it.tier}" }.ifEmpty { listOf("No available CPUs") }
        val preferredCpu = strongestProfiledRunnableCpu()?.id ?: runnableCpus.firstOrNull()?.id
        val preferredIndex = memoryCpuIds.indexOf(preferredCpu)
        if (preferredIndex >= 0 && memoryCpuSelection !in memoryCpuIds.indices) memoryCpuSelection = preferredIndex
        addChoice("Single-core CPU", cpuOptions, memoryCpuSelection.coerceAtMost(cpuOptions.lastIndex)) { memoryCpuSelection = it }
        addChoice(
            "Memory test",
            listOf("Full memory suite", "Cache working-set sweep", "Large-array streaming", "Latency sweep · pointer chase"),
            memoryTestSelection
        ) { memoryTestSelection = it }
        addAction("Run memory benchmark", primary = true) {
            val kind = when (memoryTestSelection) {
                1 -> MemoryRunKind.CACHE
                2 -> MemoryRunKind.STREAM
                3 -> MemoryRunKind.LATENCY
                else -> MemoryRunKind.FULL
            }
            startMemoryBenchmark(kind)
        }
        addAction("Benchmark history") { showHistory() }
    }

    private fun buildProgress(title: String, cancellable: Boolean = true) {
        baseLayout(title)
        progressCanCancel = cancellable
        addProgressElement("Preparing…", "Getting the workload ready", 0f, cancellable)
    }

    private fun updateProgressUi(label: String, message: String, fraction: Float) {
        runOnUiThread {
            if (screenElements.firstOrNull() is UiElement.Progress) {
                addProgressElement(label, message, fraction, progressCanCancel)
            }
        }
    }

    private fun postProgress(label: String, message: String, completed: Int, total: Int) =
        postProgressFraction(label, message, completed.toDouble(), total)

    private fun postProgressFraction(label: String, message: String, completed: Double, total: Int) {
        val fraction = (completed / total.coerceAtLeast(1).toDouble()).toFloat().coerceIn(0f, 1f)
        if (running) updateProgressUi(label, message, fraction)
    }

    private fun coolDown(seconds: Int, label: String, completed: Int, total: Int): Boolean {
        for (left in seconds downTo 1) {
            if (cancelRequested) return false
            postProgress(label, "Resting · ${left}s remaining", completed, total)
            Thread.sleep(1000)
        }
        return !cancelRequested
    }

    private fun coolDownMillis(durationMs: Long, label: String, completed: Int, total: Int): Boolean {
        val deadline = SystemClock.elapsedRealtime() + durationMs
        while (true) {
            if (cancelRequested) return false
            val remaining = deadline - SystemClock.elapsedRealtime()
            if (remaining <= 0L) return !cancelRequested
            val seconds = (remaining + 999L) / 1000L
            postProgress(label, "Resting · ${seconds}s remaining", completed, total)
            Thread.sleep(minOf(remaining, 250L))
        }
    }

    private fun startCpuBenchmark(
        includeMulti: Boolean,
        includeSingle: Boolean,
        overrideCpuId: Int? = null
    ) {
        if (running) return
        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        val runnableCpus = cpus.filter { it.runnable }
        val possibleIds = cpus.filter { it.possible }.map { it.id }.toSet()
        val initialSingleCpu = if (!includeSingle) null else if (overrideCpuId != null) {
            overrideCpuId.takeIf { it in possibleIds }
        } else {
            automaticSingleCoreCpu(possibleIds)
        }
        val usedStartupTarget = overrideCpuId == null && singleCoreTargetCpu != null &&
            initialSingleCpu == singleCoreTargetCpu

        if (includeSingle && initialSingleCpu == null) {
            val message = if (overrideCpuId != null) {
                "The requested CPU is not listed in the kernel possible CPU set."
            } else {
                "No runnable CPU has a valid prebench profile. Refresh the CPU profile before running a combined benchmark."
            }
            Toast.makeText(this, message, Toast.LENGTH_LONG).show()
            return
        }
        if (includeMulti && runnableCpus.isEmpty()) {
            Toast.makeText(this, "No online CPUs are available to this app", Toast.LENGTH_LONG).show()
            return
        }
        if (!includeMulti && !includeSingle) return

        val expectedMultiCpus = runnableCpus.map { it.id }.sorted()
        val taskCount = (if (includeMulti) cpuWorkloads.size else 0) +
            (if (includeSingle) cpuWorkloads.size else 0)
        // Compatibility hint only: native multi-core execution derives its
        // actual worker count from /sys/devices/system/cpu/possible.
        val threadCount = runnableCpus.size.coerceAtLeast(1)
        val isDeveloperOverride = overrideCpuId != null
        running = true
        cancelRequested = false
        buildProgress(if (isDeveloperOverride) "Running developer single-core override" else "Running CPU benchmark")
        executor.execute {
            val results = mutableListOf<CpuResult>()
            var completed = 0
            var activeSingleCpu: Int? = initialSingleCpu
            var singlePhaseFailure: String? = null
            val startWall = System.currentTimeMillis()
            val startElapsed = SystemClock.elapsedRealtime()

            try {
                if (includeMulti) {
                    for (workload in cpuWorkloads) {
                        if (cancelRequested) break
                        // Retain the four-second recovery interval between
                        // multi-core workloads; each test has just saturated
                        // every possible CPU.
                        if (completed > 0 && !coolDownMillis(cpuInterTestCooldownMs, "Resting between tests", completed, taskCount)) break
                        postProgress(
                            "Multi-core · ${workload.name}",
                            "Measuring performance across available CPU cores",
                            completed,
                            taskCount
                        )
                        val data = JSONObject(
                            BenchmarkNative.runWorkload(
                                workload.id, threadCount,
                                2000, 2000, -1
                            )
                        )
                        val targetArray = data.optJSONArray("targetCpus")
                        val benchmarkCpus = if (targetArray != null) {
                            (0 until targetArray.length()).mapNotNull { index ->
                                targetArray.optInt(index, -1).takeIf { it >= 0 }
                            }
                        } else emptyList()
                        results += parseCpuResult(
                            data, workload, "MULTI", null,
                            benchmarkCpus.ifEmpty { expectedMultiCpus }
                        )
                        completed++
                    }
                }

                if (!cancelRequested && includeSingle) {
                    // Keep the selected CPU active through the suite while
                    // applying the user's configured recovery interval between
                    // each workload lane. Placement is checked during work and cooldown.
                    if (includeMulti && completed > 0 &&
                        !coolDownMillis(cpuInterTestCooldownMs, "Letting the processor cool", completed, taskCount)) {
                        // Cancellation is handled by the incomplete-run path.
                    }

                    if (!cancelRequested && !isDeveloperOverride && !usedStartupTarget) {
                        // Only without a startup target: fall back to the
                        // 0.9.0 rule (strongest profiled core online now).
                        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
                        activeSingleCpu = strongestProfiledRunnableCpu()?.id
                        if (activeSingleCpu == null) {
                            singlePhaseFailure =
                                "Insomniac could not identify an available high-performance CPU. Refresh the device profile and try again."
                        }
                    }

                    if (!cancelRequested && activeSingleCpu != null) {
                        val cpu = activeSingleCpu!!
                        postProgress(
                            if (isDeveloperOverride) "Developer override · CPU $cpu"
                            else "Single-core benchmark",
                            if (isDeveloperOverride) "Measuring on the selected CPU"
                            else "Measuring single-core performance",
                            completed,
                            taskCount
                        )
                        BenchmarkNative.beginSingleCoreSuite()
                        if (!cancelRequested) {
                            // runSingleCoreSuite is a synchronous JNI call. Poll
                            // its native progress counter from a separate thread
                            // so the UI continues to move through each workload
                            // while the native worker remains pinned and busy.
                            val keepPolling = AtomicBoolean(true)
                            val progressPoller = Thread({
                                while (keepPolling.get() && !cancelRequested) {
                                    val suiteUnits = try {
                                        BenchmarkNative.getSingleCoreSuiteProgress().coerceIn(0, 10000)
                                    } catch (_: Exception) {
                                        0
                                    }
                                    val laneIndex = (suiteUnits / 1000).coerceIn(0, cpuWorkloads.lastIndex)
                                    val lanePermille = if (suiteUnits >= 10000) 1000 else suiteUnits % 1000
                                    val workloadName = cpuWorkloads[laneIndex].name.substringBefore(" · ")
                                    val detail = if (lanePermille >= 900 && laneIndex < cpuWorkloads.lastIndex)
                                        "Cooling down before the next workload · $workloadName"
                                    else "Measuring $workloadName · ${lanePermille / 10}%"
                                    postProgressFraction(
                                        if (isDeveloperOverride) "Developer override · CPU $cpu" else "Single-core benchmark",
                                        detail,
                                        completed.toDouble() + suiteUnits / 1000.0,
                                        taskCount
                                    )
                                    try {
                                        Thread.sleep(100)
                                    } catch (_: InterruptedException) {
                                        break
                                    }
                                }
                            }, "Insomniac-SingleCore-Progress").apply {
                                isDaemon = true
                                start()
                            }
                            val suiteText = try {
                                BenchmarkNative.runSingleCoreSuite(cpu, 2000, 2000, cpuInterTestCooldownMs.toInt())
                            } finally {
                                keepPolling.set(false)
                                progressPoller.join()
                            }
                            val suite = JSONObject(suiteText)
                            val laneArray = suite.optJSONArray("results") ?: JSONArray()
                            for (index in 0 until laneArray.length()) {
                                val lane = laneArray.optJSONObject(index) ?: continue
                                val workloadId = lane.optInt("workloadId", -1)
                                val workload = cpuWorkloads.firstOrNull { it.id == workloadId } ?: continue
                                results += parseCpuResult(lane, workload, "SINGLE", cpu, listOf(cpu))
                            }
                            completed += results.count { it.mode == "SINGLE" }
                            postProgress(
                                if (isDeveloperOverride) "Developer override complete · CPU $cpu" else "Single-core benchmark complete",
                                "All ten workloads completed",
                                completed,
                                taskCount
                            )
                        }
                    }
                }

                // Keep a complete run even when an affinity lane fails. Invalid
                // lanes remain visible for diagnosis, but cpuScore() withholds them.
                val complete = !cancelRequested && results.size == taskCount
                if (complete) {
                    val duration = SystemClock.elapsedRealtime() - startElapsed
                    val recordedThreadCount = results.firstOrNull { it.mode == "MULTI" }?.threadsUsed
                        ?: if (includeSingle) 1 else threadCount
                    val actualSingleTargets = results.filter { it.mode == "SINGLE" }
                        .mapNotNull { it.cpuId }.distinct()
                    val run = makeRunRecord("CPU", startWall, duration, recordedThreadCount, actualSingleTargets)
                    run.put("benchmarkType", if (isDeveloperOverride) "DEVELOPER_OVERRIDE" else "STANDARD")
                    run.put("measurementEngine", if (isDeveloperOverride) "TB-9.3-OVERRIDE" else "TB-9.3")
                    run.put("cpuTopology", cpuTopologyJson(cpus))
                    run.put("singleCoreTarget", activeSingleCpu ?: JSONObject.NULL)
                    run.put("singleCoreTargetMode", when {
                        isDeveloperOverride -> "MANUAL_OVERRIDE"
                        !includeSingle -> "NONE"
                        usedStartupTarget -> "AUTO_STARTUP_PREBENCH"
                        else -> "AUTO_PREBENCH_MAX_RUNNABLE_AT_SINGLE_PHASE"
                    })
                    val array = JSONArray()
                    results.forEach { array.put(cpuResultToJson(it, isDeveloperOverride)) }
                    run.put("results", array)
                    appendHistory(run)
                    runOnUiThread { showCpuResults(results, isDeveloperOverride) }
                } else {
                    runOnUiThread {
                        running = false
                        if (isDeveloperOverride) showDeveloperSettings() else buildHome(HomeSection.CPU)
                        addText(
                            when {
                                cancelRequested -> "CPU benchmark cancelled. Partial results were not saved."
                                singlePhaseFailure != null -> singlePhaseFailure!!
                                else -> "The benchmark could not complete all tests. No result was saved."
                            },
                            14f,
                            warning = true
                        )
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    running = false
                    if (isDeveloperOverride) showDeveloperSettings() else buildHome(HomeSection.CPU)
                    addText("The CPU benchmark could not be completed. Please retry after the device has cooled down.", 14f, warning = true)
                }
            }
        }
    }

    private fun cpuTopologyJson(items: List<Cpu>): JSONArray = JSONArray().apply {
        items.forEach { cpu ->
            put(JSONObject()
                .put("id", cpu.id)
                .put("present", cpu.present)
                .put("presenceKnown", cpu.presenceKnown)
                .put("possibleFallback", cpu.possibleFallback)
                .put("online", cpu.online)
                .put("onlineKnown", cpu.onlineKnown)
                .put("allowed", cpu.allowed)
                .put("affinityKnown", cpu.affinityKnown)
                .put("capacity", cpu.capacity)
                .put("clusterId", cpu.clusterId)
                .put("tier", cpu.tier)
                .put("performanceIndex", cpu.performanceIndex ?: JSONObject.NULL)
                .put("tierConfidence", cpu.tierConfidence)
                .put("probeCompiler", coreProfiles[cpu.id]?.compiler ?: JSONObject.NULL)
                .put("probeAes", coreProfiles[cpu.id]?.aes ?: JSONObject.NULL)
                .put("probeSgemm", coreProfiles[cpu.id]?.sgemm ?: JSONObject.NULL)
                .put("probeBusyPercent", coreProfiles[cpu.id]?.busyPercent ?: JSONObject.NULL)
                .put("probeCompletedAt", coreProfiles[cpu.id]?.completedAt ?: JSONObject.NULL))
        }
    }

    private fun parseCpuResult(
        data: JSONObject,
        workload: CpuWorkload,
        mode: String,
        cpuId: Int?,
        expectedCpus: List<Int>
    ): CpuResult {
        val cpuArray = data.optJSONArray("executionCpus") ?: JSONArray()
        val observed = (0 until cpuArray.length()).mapNotNull { cpuArray.optInt(it, -1).takeIf { id -> id >= 0 } }
        val endArray = data.optJSONArray("executionCpusEnd") ?: JSONArray()
        val observedEnd = (0 until endArray.length()).mapNotNull { endArray.optInt(it, -1).takeIf { id -> id >= 0 } }
        // A target that hotplug has unplugged since startup still carries its
        // prebench tier instead of "OFFLINE".
        val core = cpuId?.let { id ->
            cpus.firstOrNull { it.id == id && it.performanceIndex != null }
                ?: prebenchSnapshot.firstOrNull { it.id == id && it.performanceIndex != null }
                ?: cpus.firstOrNull { it.id == id }
        }
        return CpuResult(
            workloadId = workload.id,
            name = workload.name,
            mode = mode,
            throughput = data.optDouble("throughput", 0.0).coerceAtLeast(0.0),
            cpuId = cpuId,
            affinityApplied = data.optBoolean("affinityApplied", false) && data.optBoolean("ok", false),
            executionCpu = data.optInt("executionCpu", -1),
            executionCpus = observed,
            executionCpusEnd = observedEnd,
            expectedCpus = expectedCpus,
            threadsUsed = data.optInt("threadsUsed", 1).coerceAtLeast(1),
            coreTier = core?.tier ?: "UNKNOWN",
            corePerformanceIndex = core?.performanceIndex,
            pinAttempts = data.optInt("pinAttempts", 0),
            pinErrno = data.optInt("pinErrno", 0),
            affinityMaskAfterPin = data.optInt("affinityMaskCountAfterPin", -1),
            affinityMaskAtWarmupEnd = data.optInt("affinityMaskCountAtWarmupEnd", -1),
            affinityMaskAtMeasureStart = data.optInt("affinityMaskCountAtMeasureStart", -1),
            affinityMaskAtMeasureEnd = data.optInt("affinityMaskCountAtMeasureEnd", -1),
            nativeAffinityError = data.optString("error", ""),
            tolerantPlacement = data.optBoolean("tolerantPlacement", false),
            coresExpected = data.optInt("coresExpected", 0),
            placementEvents = data.optInt("placementEvents", 0),
            repins = data.optInt("repins", 0),
            discardedSlices = data.optInt("discardedSlices", 0),
            unavailableCpus = jsonIntList(data.optJSONArray("unavailableCpus")),
            restrictedCpus = jsonIntList(data.optJSONArray("restrictedCpus")),
            aesImplementation = data.optString("aesImplementation", "")
        )
    }

    private fun jsonIntList(array: JSONArray?): List<Int> {
        if (array == null) return emptyList()
        return (0 until array.length()).mapNotNull { array.optInt(it, -1).takeIf { id -> id >= 0 } }
    }

    private fun cpuResultToJson(result: CpuResult, isDeveloperOverride: Boolean, isScoreBuilder: Boolean = false): JSONObject {
        return JSONObject()
            .put("workloadId", result.workloadId)
            .put("name", result.name)
            .put("mode", result.mode)
            .put("multi", result.isMulti)
            .put("throughput", result.throughput)
            .put("cpuId", result.cpuId ?: JSONObject.NULL)
            .put("affinityApplied", result.affinityApplied)
            .put("executionCpu", result.executionCpu)
            .put("executionCpus", JSONArray(result.executionCpus))
            .put("executionCpusEnd", JSONArray(result.executionCpusEnd))
            .put("expectedCpus", JSONArray(result.expectedCpus))
            .put("threadsUsed", result.threadsUsed)
            .put("coreTier", result.coreTier)
            .put("corePerformanceIndex", result.corePerformanceIndex ?: JSONObject.NULL)
            .put("pinAttempts", result.pinAttempts)
            .put("pinErrno", result.pinErrno)
            .put("affinityMaskCountAfterPin", result.affinityMaskAfterPin)
            .put("affinityMaskCountAtWarmupEnd", result.affinityMaskAtWarmupEnd)
            .put("affinityMaskCountAtMeasureStart", result.affinityMaskAtMeasureStart)
            .put("affinityMaskCountAtMeasureEnd", result.affinityMaskAtMeasureEnd)
            .put("nativeAffinityError", result.nativeAffinityError)
            .put("tolerantPlacement", result.tolerantPlacement)
            .put("coresExpected", result.coresExpected)
            .put("placementEvents", result.placementEvents)
            .put("repins", result.repins)
            .put("discardedSlices", result.discardedSlices)
            .put("unavailableCpus", JSONArray(result.unavailableCpus))
            .put("restrictedCpus", JSONArray(result.restrictedCpus))
            .put("aesImplementation", result.aesImplementation)
            .put("measurementEngine", when {
                isScoreBuilder -> "TB-9.0-SCORE-BUILDER"
                isDeveloperOverride -> "TB-9.3-OVERRIDE"
                else -> "TB-9.3"
            })
            .put("normalizedScore", if (result.valid) Baseline.score(this, result.workloadId, result.throughput) ?: JSONObject.NULL else JSONObject.NULL)
            .put("scoreVersion", Baseline.VERSION)
    }

    private fun parseCpuResult(item: JSONObject): CpuResult {
        val name = item.optString("name", "Unknown workload")
        val id = item.optInt("workloadId", workloadIdFromName(name))
        val cpuId = if (item.isNull("cpuId")) null else item.optInt("cpuId", -1).takeIf { it >= 0 }
        val mode = item.optString(
            "mode",
            if (item.optBoolean("multi", false)) "MULTI" else "SINGLE"
        )
        val array = item.optJSONArray("executionCpus") ?: JSONArray()
        val observed = (0 until array.length()).mapNotNull { array.optInt(it, -1).takeIf { idValue -> idValue >= 0 } }
        val endArray = item.optJSONArray("executionCpusEnd") ?: JSONArray()
        val observedEnd = (0 until endArray.length()).mapNotNull { endArray.optInt(it, -1).takeIf { idValue -> idValue >= 0 } }
        val expectedArray = item.optJSONArray("expectedCpus") ?: JSONArray()
        val expected = (0 until expectedArray.length()).mapNotNull { expectedArray.optInt(it, -1).takeIf { idValue -> idValue >= 0 } }
        return CpuResult(
            workloadId = id,
            name = name,
            mode = mode,
            throughput = item.optDouble("throughput", 0.0).coerceAtLeast(0.0),
            cpuId = cpuId,
            affinityApplied = item.optBoolean("affinityApplied", false),
            executionCpu = item.optInt("executionCpu", -1),
            executionCpus = observed,
            executionCpusEnd = observedEnd,
            expectedCpus = expected,
            threadsUsed = item.optInt("threadsUsed", 1).coerceAtLeast(1),
            coreTier = item.optString("coreTier", "UNKNOWN"),
            corePerformanceIndex = if (item.isNull("corePerformanceIndex")) null else
                item.optDouble("corePerformanceIndex", Double.NaN).takeIf { it.isFinite() && it > 0.0 },
            storedScore = if (item.isNull("normalizedScore")) null else
                item.optDouble("normalizedScore", Double.NaN).takeIf { it.isFinite() && it > 0.0 },
            scoreVersion = item.optString("scoreVersion", ""),
            pinAttempts = item.optInt("pinAttempts", 0),
            pinErrno = item.optInt("pinErrno", 0),
            affinityMaskAfterPin = item.optInt("affinityMaskCountAfterPin", -1),
            affinityMaskAtWarmupEnd = item.optInt("affinityMaskCountAtWarmupEnd", -1),
            affinityMaskAtMeasureStart = item.optInt("affinityMaskCountAtMeasureStart", -1),
            affinityMaskAtMeasureEnd = item.optInt("affinityMaskCountAtMeasureEnd", -1),
            nativeAffinityError = item.optString("nativeAffinityError", item.optString("error", "")),
            tolerantPlacement = item.optBoolean("tolerantPlacement", false),
            coresExpected = item.optInt("coresExpected", 0),
            placementEvents = item.optInt("placementEvents", 0),
            repins = item.optInt("repins", 0),
            discardedSlices = item.optInt("discardedSlices", 0),
            unavailableCpus = jsonIntList(item.optJSONArray("unavailableCpus")),
            restrictedCpus = jsonIntList(item.optJSONArray("restrictedCpus")),
            aesImplementation = item.optString("aesImplementation", "")
        )
    }

    private fun workloadIdFromName(name: String): Int = when {
        name.startsWith("Video encoding", true) -> 0
        // The compiler/IR workload is retained as a legacy 0.4.0 history name.
        name.startsWith("Compiler", true) -> 0
        name.startsWith("Min-cost route", true) -> 1
        name.startsWith("AES-256", true) -> 2
        name.startsWith("Ray tracing", true) -> 3
        name.startsWith("Molecular dynamics", true) -> 4
        name.startsWith("FP32 lattice", true) -> 5
        name.startsWith("Tensor-field evolution", true) -> 6
        name.startsWith("Finite-element tomography", true) -> 7
        name.startsWith("Discrete-event network", true) -> 8
        name.startsWith("High-compression data", true) -> 9
        // Preserve name-based loading for 0.4.0 and earlier history records.
        name.startsWith("DEFLATE", true) -> 1
        name.startsWith("AES-128", true) -> 2
        name.startsWith("SGEMM", true) -> 3
        name.startsWith("HDR", true) -> 4
        else -> -1
    }

    private fun cpuScore(results: List<CpuResult>): Double? {
        val byId = results.associateBy { it.workloadId }
        if ((0..9).any { it !in byId }) return null
        val scores = (0..9).map { id ->
            val result = byId[id] ?: return null
            if (!result.valid) return null
            (result.storedScore ?: Baseline.score(this, id, result.throughput)) ?: return null
        }
        // Crypto-weighted aggregate only for results on the current baseline;
        // runs saved by older versions keep the equal-weight total they had.
        return if ((0..9).all { byId[it]?.scoreVersion == Baseline.VERSION })
            Baseline.weightedAggregate((0..9).zip(scores).toMap())
        else
            Baseline.geometricMean(scores)
    }

    private fun formatRawThroughput(result: CpuResult): String {
        val value = result.throughput
        if (!value.isFinite() || value < 0.0) return "—"
        // Historical 0.3.x / 0.4.0 units must not be reinterpreted using 0.5.0 IDs.
        if (result.name.startsWith("Compiler", true)) {
            return String.format(Locale.US, "%,.0f MB/s source · legacy", value / 1_000_000.0)
        }
        if (result.name.startsWith("DEFLATE", true)) {
            return String.format(Locale.US, "%,.0f MB/s input · round-trip", value / 1_000_000.0)
        }
        if (result.name.startsWith("SGEMM", true)) {
            return String.format(Locale.US, "%.0f GFLOP/s · legacy", value / 1_000_000_000.0)
        }
        if (result.name.startsWith("HDR", true)) {
            return String.format(Locale.US, "%.0f MPix/s · legacy", value / 1_000_000.0)
        }
        return when (result.workloadId) {
            0 -> String.format(Locale.US, "%.0f MPix/s", value / 1_000_000.0)
            1 -> String.format(Locale.US, "%,.0f solves/s", value)
            2 -> String.format(Locale.US, "%,.0f MB/s", value / 1_000_000.0) +
                (if (result.aesImplementation.isNotBlank()) " · ${result.aesImplementation}" else "")
            3 -> String.format(Locale.US, "%.0f MPix/s", value / 1_000_000.0)
            4 -> String.format(Locale.US, "%.0f M pair interactions/s", value / 1_000_000.0)
            5 -> String.format(Locale.US, "%.2f M FP32 lattice-cell updates/s", value / 1_000_000.0)
            6 -> String.format(Locale.US, "%.2f M field-cell updates/s", value / 1_000_000.0)
            7 -> String.format(Locale.US, "%.2f M finite-element DOF iterations/s", value / 1_000_000.0)
            8 -> String.format(Locale.US, "%.2f M network events/s", value / 1_000_000.0)
            9 -> String.format(Locale.US, "%.2f MB/s input · DEFLATE round-trip", value / 1_000_000.0)
            else -> String.format(Locale.US, "%,.0f units/s", value)
        }
    }

    // Scores below 10 (for example software AES on an ARMv7 phone against the
    // hardware-AES reference) keep one decimal so they do not collapse to 0/1/2.
    private fun formatScore(score: Double?): String =
        score?.let { String.format(Locale.US, if (it < 10.0) "%.1f" else "%.0f", it) } ?: "—"

    private fun scoreLabel(result: CpuResult): String {
        if (!result.valid) return "Invalid affinity"
        val currentSuite = when (result.workloadId) {
            0 -> result.name.startsWith("Video encoding", true)
            1 -> result.name.startsWith("Min-cost route planning", true)
            2 -> result.name.startsWith("AES-256 CTR", true)
            3 -> result.name.startsWith("Ray tracing", true)
            4 -> result.name.startsWith("Molecular dynamics", true)
            5 -> result.name.startsWith("FP32 lattice", true)
            6 -> result.name.startsWith("Tensor-field evolution", true)
            7 -> result.name.startsWith("Finite-element tomography", true)
            8 -> result.name.startsWith("Discrete-event network", true)
            9 -> result.name.startsWith("High-compression data", true)
            else -> false
        }
        val score = result.storedScore ?: if (currentSuite)
            Baseline.score(this, result.workloadId, result.throughput) else null
        return score?.let { "${formatScore(it)} pts" } ?: "No calibrated score"
    }

    private fun affinityLabel(result: CpuResult): String {
        return when {
            !result.affinityApplied -> "Affinity failed"
            result.cpuId != null && result.executionCpu != result.cpuId ->
                "CPU mismatch · requested ${result.cpuId}, observed ${result.executionCpu}"
            result.cpuId != null -> "Pinned to CPU ${result.executionCpu} · ${result.coreTier}"
            result.executionCpus.isNotEmpty() && result.unavailableCpus.isNotEmpty() ->
                "Ran on ${result.executionCpus.distinct().size} cores · CPUs ${result.unavailableCpus.joinToString()} stayed offline (hotplug)"
            result.executionCpus.isNotEmpty() ->
                "Workers observed on CPUs ${result.executionCpus.distinct().sorted().joinToString()} · end ${result.executionCpusEnd.distinct().sorted().joinToString()}"
            else -> "Affinity applied · worker CPU not recorded"
        }
    }

    private fun scoreBuilderPreferences() = getSharedPreferences("score_builder", MODE_PRIVATE)

    private fun loadScoreBuilderBest() {
        scoreBuilderBest.clear()
        val raw = scoreBuilderPreferences().getString("best_results", "[]") ?: "[]"
        runCatching {
            val array = JSONArray(raw)
            for (index in 0 until array.length()) {
                val item = array.optJSONObject(index) ?: continue
                val result = parseCpuResult(item)
                if (result.valid && result.workloadId in 0..9 && result.mode in setOf("SINGLE", "MULTI")) {
                    val key = result.mode to result.workloadId
                    val previous = scoreBuilderBest[key]
                    if (previous == null || result.throughput > previous.throughput) scoreBuilderBest[key] = result
                }
            }
        }
    }

    private fun persistScoreBuilderBest() {
        val array = JSONArray()
        scoreBuilderBest.values.forEach { result -> array.put(cpuResultToJson(result, false, true)) }
        scoreBuilderPreferences().edit().putString("best_results", array.toString()).apply()
    }

    private fun showScoreBuilder(message: String? = null) {
        if (running && !scoreBuilderBusy) return
        if (message != null) scoreBuilderMessage = message
        if (!scoreBuilderBusy || cpus.isEmpty()) cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        val possibleCpus = cpus.filter { it.possible }
        val lockedSingleCpu = scoreBuilderBest.values.firstOrNull { it.mode == "SINGLE" }?.cpuId
        val target = lockedSingleCpu
            ?: scoreBuilderCpuId?.takeIf { id -> possibleCpus.any { it.id == id } }
            ?: strongestProfiledRunnableCpu()?.id
            ?: possibleCpus.firstOrNull()?.id
        scoreBuilderCpuId = target
        val options = if (lockedSingleCpu != null) {
            listOf("CPU $lockedSingleCpu · locked for this score")
        } else possibleCpus.map { cpu ->
            val state = when {
                !cpu.online -> "offline"
                !cpu.allowed -> "restricted"
                else -> cpu.tier
            }
            "CPU ${cpu.id} · $state"
        }.ifEmpty { listOf("No possible CPUs detected") }
        val selected = if (lockedSingleCpu != null) 0 else possibleCpus.indexOfFirst { it.id == target }.coerceAtLeast(0)
        val entries = cpuWorkloads.map { workload ->
            val single = scoreBuilderBest["SINGLE" to workload.id]
            val multi = scoreBuilderBest["MULTI" to workload.id]
            UiScoreBuilderEntry(
                id = workload.id,
                name = workload.name.substringBefore(" · "),
                singleScore = single?.let { scoreLabel(it).removeSuffix(" pts") },
                singleThroughput = single?.let { formatRawThroughput(it) },
                multiScore = multi?.let { scoreLabel(it).removeSuffix(" pts") },
                multiThroughput = multi?.let { formatRawThroughput(it) },
                onRunSingle = { startScoreBuilderSequence(listOf("SINGLE" to workload.id)) },
                onRunMulti = { startScoreBuilderSequence(listOf("MULTI" to workload.id)) },
                singleRunning = scoreBuilderCurrent == ("SINGLE" to workload.id),
                multiRunning = scoreBuilderCurrent == ("MULTI" to workload.id)
            )
        }
        baseLayout("Score Builder")
        // As a toast: a line above the list would push it down when a run ends.
        scoreBuilderMessage?.let { Toast.makeText(this, it, Toast.LENGTH_LONG).show() }
        scoreBuilderMessage = null
        screenElements += UiElement.ScoreBuilder(
            UiScoreBuilder(
                cpuOptions = options,
                selectedCpu = selected,
                onCpuSelected = { index ->
                    if (lockedSingleCpu == null) {
                        scoreBuilderCpuId = possibleCpus.getOrNull(index)?.id
                        scoreBuilderPreferences().edit().putInt("target_cpu", scoreBuilderCpuId ?: -1).apply()
                    }
                },
                delaySeconds = scoreBuilderDelaySeconds,
                onDelayChanged = { value ->
                    scoreBuilderDelaySeconds = value.coerceIn(0, 600)
                    getSharedPreferences("app_settings", MODE_PRIVATE).edit()
                        .putInt("score_builder_delay_seconds", scoreBuilderDelaySeconds).apply()
                },
                entries = entries,
                completedCount = scoreBuilderBest.size,
                totalCount = cpuWorkloads.size * 2,
                busy = scoreBuilderBusy,
                status = scoreBuilderStatus,
                statusProgress = scoreBuilderFraction,
                onCancel = { cancelRequested = true; postScoreBuilderStatus("Stopping after this run…", scoreBuilderFraction) },
                onRunAllSingle = { startScoreBuilderSequence(cpuWorkloads.map { "SINGLE" to it.id }) },
                onRunAllMulti = { startScoreBuilderSequence(cpuWorkloads.map { "MULTI" to it.id }) },
                onRunAll = { startScoreBuilderSequence(cpuWorkloads.map { "SINGLE" to it.id } + cpuWorkloads.map { "MULTI" to it.id }) }
            )
        )
        // The actions stay while a queue runs (no layout jump); they wait for it.
        val idle = { action: () -> Unit ->
            if (scoreBuilderBusy) Toast.makeText(this, "Stop the running queue first", Toast.LENGTH_SHORT).show() else action()
        }
        if (scoreBuilderBest.size == cpuWorkloads.size * 2) {
            addAction("View optimized results", primary = true) { idle { finishScoreBuilder() } }
        }
        addAction("Clear collected results") { idle {
            addConfirmationDialog(
                "Clear Score Builder data?",
                "All individually collected best results will be removed. Saved benchmark history will remain untouched.",
                "Cancel", "Clear"
            ) {
                scoreBuilderBest.clear()
                persistScoreBuilderBest()
                scoreBuilderLastCompletedAtMs = 0L
                scoreBuilderPreferences().edit()
                    .remove("last_completed_at_wall_ms")
                    .remove("saved_result_fingerprint")
                    .apply()
                scoreBuilderStartWallMs = 0L
                scoreBuilderStartElapsedMs = 0L
                scoreBuilderMessage = null
                showScoreBuilder()
            }
        } }
        addAction("Back to developer settings") { idle { scoreBuilderMessage = null; showDeveloperSettings() } }
    }

    private var scoreBuilderStatus by mutableStateOf<String?>(null)
    private var scoreBuilderFraction by mutableFloatStateOf(0f)
    private var scoreBuilderCurrent: Pair<String, Int>? = null
    private var scoreBuilderMessage: String? = null

    // Progress stays on the Score Builder screen (rebuilt in place, so the scroll position is kept).
    private fun postScoreBuilderStatus(text: String, fraction: Float) = runOnUiThread {
        scoreBuilderStatus = text
        scoreBuilderFraction = fraction.coerceIn(0f, 1f)
        if (scoreBuilderBusy) showScoreBuilder()
    }

    /** Runs the queued workloads in order with the rest period between them. */
    private fun startScoreBuilderSequence(items: List<Pair<String, Int>>) {
        if (running || scoreBuilderBusy || items.isEmpty()) return
        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        val singleCpu = scoreBuilderCpuId
        if (items.any { it.first == "SINGLE" } && (singleCpu == null || cpus.none { it.id == singleCpu && it.possible })) {
            Toast.makeText(this, "Choose a possible CPU for the single-core test", Toast.LENGTH_LONG).show()
            return
        }
        if (items.any { it.first == "MULTI" } && cpus.none { it.runnable }) {
            Toast.makeText(this, "No CPUs are currently available to this app", Toast.LENGTH_LONG).show()
            return
        }
        val wasComplete = scoreBuilderBest.size == cpuWorkloads.size * 2
        running = true
        scoreBuilderBusy = true
        cancelRequested = false
        scoreBuilderMessage = null
        if (scoreBuilderStartWallMs == 0L) {
            scoreBuilderStartWallMs = System.currentTimeMillis()
            scoreBuilderStartElapsedMs = SystemClock.elapsedRealtime()
        }
        postScoreBuilderStatus("Starting…", 0f)
        executor.execute {
            var saved = 0
            var lastFailure: String? = null
            for ((index, item) in items.withIndex()) {
                val (mode, workloadId) = item
                val workload = cpuWorkloads.firstOrNull { it.id == workloadId } ?: continue
                val name = workload.name.substringBefore(" · ")
                val modeLabel = if (mode == "MULTI") "multi core" else "single core"
                val position = if (items.size > 1) " (${index + 1}/${items.size})" else ""
                if (scoreBuilderLastCompletedAtMs > 0L && scoreBuilderDelaySeconds > 0) {
                    val deadline = scoreBuilderLastCompletedAtMs + scoreBuilderDelaySeconds * 1000L
                    while (!cancelRequested) {
                        val remaining = deadline - System.currentTimeMillis()
                        if (remaining <= 0L) break
                        postScoreBuilderStatus("Resting ${(remaining + 999L) / 1000L} s · next: $name, $modeLabel$position", index.toFloat() / items.size)
                        Thread.sleep(minOf(remaining, 1000L))
                    }
                }
                if (cancelRequested) break
                scoreBuilderCurrent = item
                postScoreBuilderStatus("Running $name · $modeLabel$position", (index + 0.5f) / items.size)
                try {
                    runScoreBuilderWorkload(mode, workload, if (mode == "SINGLE") singleCpu else null)
                    saved++
                } catch (e: Exception) {
                    lastFailure = "$name ($modeLabel): ${e.message ?: e.javaClass.simpleName}"
                }
                scoreBuilderLastCompletedAtMs = System.currentTimeMillis()
                scoreBuilderPreferences().edit().putLong("last_completed_at_wall_ms", scoreBuilderLastCompletedAtMs).apply()
            }
            val stopped = cancelRequested
            runOnUiThread {
                running = false
                scoreBuilderBusy = false
                scoreBuilderCurrent = null
                scoreBuilderStatus = null
                val runs = if (saved == 1) "1 run" else "$saved runs"
                val message = when {
                    lastFailure != null -> "$runs saved. Failed: $lastFailure. You can retry it."
                    stopped -> "Stopped. $runs saved."
                    items.size == 1 -> "Measurement saved. You can run it again to improve the best result."
                    else -> "$runs saved. Re-run any workload to improve its best result."
                }
                // First time all 20 are in: straight to the optimized result.
                if (!wasComplete && scoreBuilderBest.size == cpuWorkloads.size * 2) finishScoreBuilder()
                else showScoreBuilder(message)
            }
        }
    }

    /** One measurement on the worker thread; keeps the best result per workload and mode. */
    private fun runScoreBuilderWorkload(mode: String, workload: CpuWorkload, singleCpu: Int?) {
        val runnable = cpus.filter { it.runnable }
        val data = JSONObject(
            BenchmarkNative.runWorkload(
                workload.id,
                if (mode == "MULTI") runnable.size.coerceAtLeast(1) else 1,
                2000,
                2000,
                singleCpu ?: -1
            )
        )
        val expected = if (mode == "SINGLE") listOf(singleCpu!!) else {
            val array = data.optJSONArray("targetCpus")
            if (array == null) runnable.map { it.id }.sorted()
            else (0 until array.length()).mapNotNull { array.optInt(it, -1).takeIf { cpu -> cpu >= 0 } }
        }
        val result = parseCpuResult(data, workload, mode, singleCpu, expected)
        if (!result.valid) throw IllegalStateException(data.optString("error", "Affinity validation failed"))
        val key = mode to workload.id
        val old = scoreBuilderBest[key]
        if (old == null || result.throughput > old.throughput) scoreBuilderBest[key] = result
        persistScoreBuilderBest()
    }

    private fun finishScoreBuilder() {
        val results = buildList {
            cpuWorkloads.forEach { workload ->
                scoreBuilderBest["SINGLE" to workload.id]?.let { add(it) }
            }
            cpuWorkloads.forEach { workload ->
                scoreBuilderBest["MULTI" to workload.id]?.let { add(it) }
            }
        }
        if (results.size != cpuWorkloads.size * 2) {
            showScoreBuilder("Some workloads are still missing.")
            return
        }
        val duration = if (scoreBuilderStartElapsedMs > 0L)
            SystemClock.elapsedRealtime() - scoreBuilderStartElapsedMs else 0L
        val target = results.firstOrNull { it.mode == "SINGLE" }?.cpuId
        val run = makeRunRecord(
            "CPU",
            scoreBuilderStartWallMs.takeIf { it > 0L } ?: System.currentTimeMillis(),
            duration,
            results.firstOrNull { it.mode == "MULTI" }?.threadsUsed ?: 1,
            listOfNotNull(target)
        )
        val fingerprint = results.joinToString("|") { result ->
            "${result.mode}:${result.workloadId}:${result.cpuId}:${java.lang.Double.doubleToLongBits(result.throughput)}"
        }
        val priorFingerprint = scoreBuilderPreferences().getString("saved_result_fingerprint", null)
        if (fingerprint != priorFingerprint) {
            run.put("benchmarkType", "SCORE_BUILDER")
            run.put("measurementEngine", "TB-9.0-SCORE-BUILDER")
            run.put("baselineVersion", Baseline.VERSION)
            run.put("scoreBuilderDescription", "This test has been optimized by the user for peak performance. It should not be compared to the results of the regular benchmark.")
            run.put("cpuTopology", cpuTopologyJson(cpus))
            run.put("results", JSONArray().apply { results.forEach { put(cpuResultToJson(it, false, true)) } })
            appendHistory(run)
            scoreBuilderPreferences().edit().putString("saved_result_fingerprint", fingerprint).apply()
        }
        scoreBuilderStartWallMs = 0L
        scoreBuilderStartElapsedMs = 0L
        showCpuResults(results, isScoreBuilder = true)
    }

    private fun categoryScore(rows: List<CpuResult>, workloadIds: List<Int>): Double? {
        val byId = rows.associateBy { it.workloadId }
        val scores = workloadIds.map { id ->
            val result = byId[id] ?: return null
            if (!result.valid) return null
            (result.storedScore ?: Baseline.score(this, id, result.throughput)) ?: return null
        }
        return Baseline.geometricMean(scores)
    }

    private fun cpuResultsElement(
        results: List<CpuResult>,
        isDeveloperOverride: Boolean = false,
        isScoreBuilder: Boolean = false
    ): UiElement.CpuResults {
        val categories = listOf(
            "Integer" to listOf(1, 8, 9),
            "Floating Point" to listOf(3, 4, 5, 6, 7),
            "Crypto" to listOf(2),
            "Video / Media" to listOf(0)
        )
        val lanes = mutableListOf<UiScoreLane>()
        val multi = results.filter { it.mode == "MULTI" }
        if (multi.isNotEmpty()) {
            lanes += UiScoreLane(
                label = "Multi Core",
                isMulti = true,
                score = cpuScore(multi)?.let(::formatScore) ?: "—",
                categories = makeUiCategories(multi, categories)
            )
        }
        val singleRows = results.filter { it.mode == "SINGLE" }
        val singles = if (isScoreBuilder) {
            val selectedCpu = singleRows.firstOrNull()?.cpuId
            mapOf(selectedCpu to singleRows.filter { it.cpuId == selectedCpu })
        } else singleRows.groupBy { it.cpuId }.toSortedMap(compareBy<Int?> { it ?: Int.MAX_VALUE })
        singles.forEach { (cpu, rows) ->
            val scoreLabel = if (isDeveloperOverride) "Single Core · CPU ${cpu ?: "?"}" else "Single Core"
            lanes += UiScoreLane(
                label = scoreLabel,
                isMulti = false,
                score = cpuScore(rows)?.let(::formatScore) ?: "—",
                categories = makeUiCategories(rows, categories),
                subtitle = if (isDeveloperOverride) "Developer override" else ""
            )
        }
        val invalid = results.count { !it.valid }
        val partialRows = multi.filter { it.partial }
        val partialNotice = if (partialRows.isEmpty()) null else {
            val used = partialRows.minOf { it.threadsUsed }
            val expected = partialRows.maxOf { it.coresExpected }
            val offline = partialRows.flatMap { it.unavailableCpus }.distinct().sorted()
            val restricted = partialRows.flatMap { it.restrictedCpus }.distinct().sorted()
            buildString {
                append("Multi-core ran on $used of $expected CPUs in at least one workload")
                if (offline.isNotEmpty()) append(" · could not be brought online: ${offline.joinToString()}")
                if (restricted.isNotEmpty()) append(" · restricted by the system: ${restricted.joinToString()}")
                append(". The score reflects the cores the device made available.")
            }
        }
        val notice = listOfNotNull(
            if (invalid > 0) "$invalid workload result(s) failed validation and were not included in the score." else null,
            if (results.isEmpty()) "No valid workload results were recorded." else null,
            partialNotice
        ).joinToString(" ").ifBlank { null }
        return UiElement.CpuResults(lanes, isScoreBuilder, isDeveloperOverride, notice)
    }

    private fun makeUiCategories(
        rows: List<CpuResult>,
        definitions: List<Pair<String, List<Int>>>
    ): List<UiScoreCategory> {
        val byId = rows.associateBy { it.workloadId }
        return definitions.map { (name, ids) ->
            val members = ids.mapNotNull { byId[it] }
            val score = categoryScore(rows, ids)?.let(::formatScore) ?: "—"
            val workloads = members.sortedBy { it.workloadId }.map { result ->
                UiWorkloadResult(
                    name = result.name.substringBefore(" · "),
                    score = if (result.valid) scoreLabel(result).removeSuffix(" pts") else "—",
                    throughput = formatRawThroughput(result),
                    valid = result.valid
                )
            }
            UiScoreCategory(name, score, workloads)
        }.filter { it.workloads.isNotEmpty() }
    }

    // ---- 0.9.7 local leaderboard and Compare -------------------------------

    private val leaderboardCategories = listOf(
        listOf(1, 8, 9),        // Integer
        listOf(3, 4, 5, 6, 7),  // Floating Point
        listOf(2),              // Crypto
        listOf(0)               // Video / Media
    )

    /** Overall and category scores of one lane of a run, or null if incomplete. */
    private fun leaderboardScores(rows: List<CpuResult>): Leaderboard.Scores? {
        val overall = cpuScore(rows) ?: return null
        return Leaderboard.Scores(overall, leaderboardCategories.map { categoryScore(rows, it) })
    }

    private fun leaderboardResultsElement(
        resultsElement: UiElement.CpuResults,
        results: List<CpuResult>,
        ownName: String,
        ownSubtitle: String,
        initialTab: Int,
        reopen: (Int) -> Unit
    ): UiElement {
        val board = Leaderboard.load(this)
        val sameScale = board.scoreVersion == Baseline.VERSION &&
            results.isNotEmpty() && results.all { it.scoreVersion == Baseline.VERSION }
        val ownSingle = if (sameScale) leaderboardScores(results.filter { it.mode == "SINGLE" }) else null
        val ownMulti = if (sameScale) leaderboardScores(results.filter { it.mode == "MULTI" }) else null
        resultsTab = initialTab
        fun lane(isMulti: Boolean): UiLeaderboard {
            val own = if (isMulti) ownMulti else ownSingle
            val modeLabel = if (isMulti) "Multi Core" else "Single Core"
            val others = board.devices.mapNotNull { device ->
                val scores = (if (isMulti) device.multi else device.single) ?: return@mapNotNull null
                device to scores
            }.sortedBy { it.second.overall }
            val entries = mutableListOf<UiLeaderboardEntry>()
            if (own != null) {
                entries += UiLeaderboardEntry(
                    name = ownName,
                    subtitle = ownSubtitle,
                    score = own.overall,
                    scoreText = formatScore(own.overall),
                    sections = leaderboardSectionLabels(own),
                    isOwn = true,
                    onCompare = null
                )
            }
            others.forEach { (device, scores) ->
                entries += UiLeaderboardEntry(
                    name = device.name,
                    subtitle = device.soc,
                    score = scores.overall,
                    scoreText = formatScore(scores.overall),
                    sections = leaderboardSectionLabels(scores),
                    isOwn = false,
                    onCompare = own?.let { ownScores ->
                        {
                            showCompare(ownName, ownSubtitle, ownScores, device.name, device.soc, scores, isMulti) {
                                reopen(if (isMulti) 2 else 1)
                            }
                        }
                    }
                )
            }
            val notice = when {
                !sameScale -> "This run was scored on an older scale, so it is not placed on the leaderboard."
                own == null -> "This run has no complete $modeLabel score, so it is not placed on the leaderboard."
                else -> null
            }
            return UiLeaderboard(isMulti, entries, notice)
        }
        return UiElement.ResultsWithLeaderboard(
            results = resultsElement,
            single = lane(false),
            multi = lane(true),
            initialTab = initialTab,
            onTabChanged = { resultsTab = it }
        )
    }

    private fun leaderboardSectionLabels(scores: Leaderboard.Scores): List<Pair<String, String>> =
        Leaderboard.SECTIONS.mapIndexed { index, (_, label) ->
            val shortLabel = when (label) {
                "Floating Point" -> "FP"
                "Video / Media" -> "Media"
                else -> label
            }
            shortLabel to formatScore(scores.sections.getOrNull(index))
        }

    /** Own score relative to the target: +25% means own = 1.25 x target. */
    private fun comparePercent(own: Double?, target: Double?): Pair<String, Boolean?> {
        if (own == null || target == null || own <= 0.0 || target <= 0.0) return "—" to null
        val relative = own / target - 1.0
        val magnitude = kotlin.math.abs(relative) * 100.0
        if (magnitude < 0.05) return "±0%" to null
        val number = if (magnitude < 10.0) String.format(Locale.US, "%.1f", magnitude)
            else String.format(Locale.US, "%.0f", magnitude)
        return (if (relative > 0.0) "+$number%" else "−$number%") to (relative > 0.0)
    }

    private fun showCompare(
        ownName: String,
        ownSubtitle: String,
        own: Leaderboard.Scores,
        targetName: String,
        targetSoc: String,
        target: Leaderboard.Scores,
        isMulti: Boolean,
        back: () -> Unit
    ) {
        compareReturn = back
        baseLayout("Compare")
        val modeLabel = if (isMulti) "Multi Core" else "Single Core"
        val rows = mutableListOf<UiCompareRow>()
        comparePercent(own.overall, target.overall).let { (text, advantage) ->
            rows += UiCompareRow("$modeLabel score", own.overall, formatScore(own.overall), target.overall,
                formatScore(target.overall), text, advantage, headline = true)
        }
        Leaderboard.SECTIONS.forEachIndexed { index, (_, label) ->
            val ownValue = own.sections.getOrNull(index)
            val targetValue = target.sections.getOrNull(index)
            val (text, advantage) = comparePercent(ownValue, targetValue)
            rows += UiCompareRow(label, ownValue, formatScore(ownValue), targetValue, formatScore(targetValue), text, advantage)
        }
        screenElements += UiElement.Compare(
            UiCompare(
                ownName = ownName,
                ownSubtitle = ownSubtitle,
                targetName = targetName,
                targetSubtitle = targetSoc,
                modeLabel = modeLabel,
                isMulti = isMulti,
                rows = rows,
                footnote = "Percentages compare $ownName with $targetName: +25% means your score is 1.25× theirs, " +
                    "−20% means it is 0.8× theirs. Leaderboard devices were measured at stock frequencies on the same " +
                    "scoring scale (${Baseline.VERSION})."
            )
        )
        addAction("Back to leaderboard", primary = true) { back() }
    }

    private fun showCpuResults(
        results: List<CpuResult>,
        isDeveloperOverride: Boolean = false,
        isScoreBuilder: Boolean = false,
        initialTab: Int = 0
    ) {
        running = false
        baseLayout(if (isScoreBuilder) "Optimized results" else "Benchmark results")
        val resultsElement = cpuResultsElement(results, isDeveloperOverride, isScoreBuilder)
        if (isDeveloperOverride || isScoreBuilder) {
            // Score Builder and developer override screens are unchanged.
            screenElements += resultsElement
        } else {
            screenElements += leaderboardResultsElement(
                resultsElement, results,
                ownName = "Your device",
                ownSubtitle = "${Build.MANUFACTURER} ${Build.MODEL}".trim(),
                initialTab = initialTab
            ) { tab -> showCpuResults(results, initialTab = tab) }
        }
        if (!isDeveloperOverride) {
            cpuResultFile(results, optimized = isScoreBuilder)?.let { file ->
                addResultActions(file, if (isScoreBuilder) "Share optimized result file" else "Share result file")
            }
        }
        addAction(if (isDeveloperOverride || isScoreBuilder) "Developer settings" else "CPU benchmark", primary = isDeveloperOverride) {
            if (isDeveloperOverride || isScoreBuilder) showDeveloperSettings() else buildHome(HomeSection.CPU)
        }
        if (isScoreBuilder) {
            addAction("Build another optimized score") {
                scoreBuilderBest.clear()
                persistScoreBuilderBest()
                scoreBuilderLastCompletedAtMs = 0L
                scoreBuilderPreferences().edit()
                    .remove("last_completed_at_wall_ms")
                    .remove("saved_result_fingerprint")
                    .apply()
                scoreBuilderStartWallMs = 0L
                scoreBuilderStartElapsedMs = 0L
                showScoreBuilder()
            }
        }
        addAction("Benchmark history") { showHistory() }
    }

    private fun memoryPlans(kind: MemoryRunKind, streamArrayBytes: Long, latencyMaxBytes: Long): List<MemoryPlan> {
        val plans = mutableListOf<MemoryPlan>()
        if (kind == MemoryRunKind.FULL || kind == MemoryRunKind.CACHE) {
            // TRIAD touches three arrays, so the working set is 3x the array
            // size. 0.9.0 started at 16 KiB per array (48 KiB), which already
            // spilled out of a 32 KiB L1D; the sweep now starts at 4 KiB per
            // array (12 KiB) and doubles up to 4 MiB per array (12 MiB).
            // Every worker owns its arrays, so multi-core runs keep the same
            // per-core footprint instead of splitting it between threads.
            var bytes = 4L * 1024L
            while (bytes <= 4L * 1024L * 1024L) {
                plans += MemoryPlan(
                    "CACHE", 3, "TRIAD", bytes, 800,
                    "Cache sweep · ${formatBytes(bytes * 3L)} working set (3 × ${formatBytes(bytes)})",
                    perThreadArrays = true
                )
                bytes *= 2L
            }
        }
        if (kind == MemoryRunKind.FULL || kind == MemoryRunKind.STREAM) {
            streamKernels.forEach { (id, name) ->
                plans += MemoryPlan(
                    "STREAM", id, name, streamArrayBytes, 1500,
                    "Large-array streaming · $name"
                )
            }
        }
        if (kind == MemoryRunKind.FULL || kind == MemoryRunKind.LATENCY) {
            // 4 KiB to latencyMaxBytes in 2^k and 1.5 x 2^k steps.
            var bytes = 4L * 1024L
            while (bytes <= latencyMaxBytes) {
                listOf(bytes, bytes + bytes / 2L).filter { it <= latencyMaxBytes }.forEach { size ->
                    plans += MemoryPlan("LATENCY", -1, "LATENCY", size, 0, "Latency · ${formatBytes(size)}")
                }
                bytes *= 2L
            }
        }
        return plans
    }

    private fun startMemoryBenchmark(kind: MemoryRunKind) {
        if (running) return
        cpus = try { detectCpus() } catch (_: Exception) { emptyList() }
        val runnableCpus = cpus.filter { it.runnable }
        if (runnableCpus.isEmpty()) {
            Toast.makeText(this, "No online CPUs are currently available to this app", Toast.LENGTH_LONG).show()
            return
        }

        val multiMode = memoryScopeSelection == 0
        val cpuId = if (multiMode) null else {
            memoryCpuIds.getOrNull(memoryCpuSelection) ?: runnableCpus.first().id
        }
        if (!multiMode && cpuId == null) {
            Toast.makeText(this, "Select a CPU for the single-core memory test", Toast.LENGTH_LONG).show()
            return
        }

        val profile = try { JSONObject(BenchmarkNative.getMemoryInfo()) } catch (_: Exception) { JSONObject() }
        val streamArrayBytes = profile.optLong("recommendedArrayBytes", 16L * 1024L * 1024L)
            .coerceIn(8L * 1024L * 1024L, 32L * 1024L * 1024L)
        // Latency sweep: up to 256 MiB (DRAM, well past any mobile L3/SLC),
        // limited to 1/8 of RAM on small devices.
        val totalRam = profile.optLong("totalRamBytes", 0L)
        val latencyMaxBytes = if (totalRam > 0L) minOf(256L * 1024L * 1024L, totalRam / 8L)
            .coerceAtLeast(16L * 1024L * 1024L) else 64L * 1024L * 1024L
        val plans = memoryPlans(kind, streamArrayBytes, latencyMaxBytes)
        val threads = if (multiMode) runnableCpus.size.coerceAtLeast(1) else 1
        val targetCpu = cpuId ?: -1
        val chosenCpus = if (cpuId != null) listOf(cpuId) else runnableCpus.map { it.id }
        // Latency is a single dependent chain, so it always runs on one CPU:
        // the selected one, or the startup single-core target in multi mode.
        val latencyCpu = cpuId ?: automaticSingleCoreCpu(cpus.filter { it.possible }.map { it.id }.toSet())
            ?: runnableCpus.first().id

        running = true
        cancelRequested = false
        buildProgress("Running memory benchmark")
        executor.execute {
            val results = mutableListOf<MemoryResult>()
            var completed = 0
            var skippedLatencyPlans = 0
            val startWall = System.currentTimeMillis()
            val startElapsed = SystemClock.elapsedRealtime()
            try {
                for ((index, plan) in plans.withIndex()) {
                    if (cancelRequested) break
                    if (plan.category == "LATENCY" && skippedLatencyPlans > 0) {
                        skippedLatencyPlans++
                        continue
                    }
                    postProgress(
                        plan.label,
                        when {
                            plan.category == "LATENCY" -> "Random pointer chase on CPU $latencyCpu"
                            multiMode -> "Measuring performance across available CPU cores"
                            else -> "Measuring performance on the selected CPU"
                        },
                        completed,
                        plans.size
                    )
                    if (plan.category == "LATENCY") {
                        val data = JSONObject(BenchmarkNative.runLatencyPoint(latencyCpu, plan.arrayBytes))
                        if (!data.optBoolean("ok", false)) {
                            val error = data.optString("error", "unknown error")
                            // Graceful end of the sweep when the device cannot
                            // give us a larger buffer; smaller sizes are kept.
                            if (error == "allocation_failed" && results.any { it.category == "LATENCY" }) {
                                skippedLatencyPlans = 1
                                continue
                            }
                            throw IllegalStateException("Memory workload ${plan.label} failed: $error")
                        }
                        results += parseMemoryResult(data, plan, "SINGLE", latencyCpu)
                    } else {
                        val data = JSONObject(
                            BenchmarkNative.runMemoryWorkload(
                                plan.kernelId,
                                threads,
                                plan.durationMs,
                                targetCpu,
                                plan.arrayBytes,
                                plan.perThreadArrays
                            )
                        )
                        if (!data.optBoolean("ok", false)) {
                            throw IllegalStateException("Memory workload ${plan.label} failed: ${data.optString("error", "unknown error")}")
                        }
                        results += parseMemoryResult(data, plan, if (multiMode) "MULTI" else "SINGLE", cpuId)
                    }
                    completed++
                    // The latency chase is a single light thread: no rest
                    // between two latency points. Other plans keep the 1 s rest.
                    val next = plans.getOrNull(index + 1)
                    val bothLatency = plan.category == "LATENCY" && next?.category == "LATENCY"
                    if (index != plans.lastIndex && !bothLatency &&
                        !coolDown(1, "Memory test cooldown", completed, plans.size)
                    ) break
                }

                // Keep complete memory measurements even if an affinity check fails;
                // the result is marked invalid and is not silently discarded.
                if (!cancelRequested && results.size + skippedLatencyPlans == plans.size) {
                    val duration = SystemClock.elapsedRealtime() - startElapsed
                    val run = makeRunRecord(
                        "MEMORY",
                        startWall,
                        duration,
                        if (multiMode) threads else 1,
                        chosenCpus
                    )
                    run.put("measurementEngine", "TB-6.3")
                    run.put("cpuTopology", cpuTopologyJson(cpus))
                    run.put("memoryMode", if (multiMode) "MULTI" else "SINGLE")
                    run.put("memoryResults", JSONArray().apply {
                        results.forEach { put(memoryResultToJson(it)) }
                    })
                    run.put("streamArrayBytes", streamArrayBytes)
                    run.put("largestCpuCacheBytes", profile.optLong("largestCpuCacheBytes", 0L))
                    if (results.any { it.category == "LATENCY" }) {
                        run.put("latencyCpu", latencyCpu)
                        run.put("latencySweepTruncated", skippedLatencyPlans > 0)
                    }
                    appendHistory(run)
                    runOnUiThread { showMemoryResults(results, run) }
                } else {
                    runOnUiThread {
                        running = false
                        buildHome(HomeSection.MEMORY)
                        addText(
                            if (cancelRequested) "Memory benchmark cancelled. Partial results were not saved."
                            else "The memory benchmark could not complete all measurements. The run was not saved.",
                            14f,
                            warning = true
                        )
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    running = false
                    buildHome(HomeSection.MEMORY)
                    addText("The memory benchmark could not be completed. Please retry after the device has cooled down.", 14f, warning = true)
                }
            }
        }
    }

    private fun parseMemoryResult(
        data: JSONObject,
        plan: MemoryPlan,
        mode: String,
        cpuId: Int?
    ): MemoryResult {
        val array = data.optJSONArray("executionCpus") ?: JSONArray()
        val observed = (0 until array.length()).mapNotNull { array.optInt(it, -1).takeIf { id -> id >= 0 } }
        // Multi-core runs report the CPUs the native runner actually pinned
        // (every present CPU it could activate).
        val nativeTargets = jsonIntList(data.optJSONArray("targetCpus"))
        return MemoryResult(
            category = plan.category,
            kernelId = plan.kernelId,
            kernel = data.optString("kernel", plan.kernelName),
            arrayBytes = data.optLong("arrayBytes", plan.arrayBytes),
            totalWorkingSetBytes = data.optLong("totalWorkingSetBytes", plan.arrayBytes * 3L),
            throughputBytesPerSec = data.optDouble("throughputBytesPerSec", 0.0).coerceAtLeast(0.0),
            logicalBytes = data.optLong("logicalBytes", 0L).coerceAtLeast(0L),
            elapsedSeconds = data.optDouble("elapsedSeconds", 0.0).coerceAtLeast(0.0),
            mode = mode,
            cpuId = cpuId,
            threadsUsed = data.optInt("threadsUsed", 1).coerceAtLeast(1),
            affinityApplied = data.optBoolean("affinityApplied", false) && data.optBoolean("ok", false),
            executionCpu = data.optInt("executionCpu", -1),
            executionCpus = observed,
            executionCpusEnd = (0 until (data.optJSONArray("executionCpusEnd") ?: JSONArray()).length())
                .mapNotNull { i -> data.optJSONArray("executionCpusEnd")?.optInt(i, -1)?.takeIf { it >= 0 } },
            expectedCpus = if (mode == "SINGLE") listOfNotNull(cpuId)
                else nativeTargets.ifEmpty { cpus.filter { it.runnable }.map { it.id } }.sorted(),
            latencyNs = if (plan.category == "LATENCY")
                data.optDouble("latencyNs", Double.NaN).takeIf { it.isFinite() && it > 0.0 } else null,
            perThreadArrays = data.optBoolean("perThreadArrays", false)
        )
    }

    private fun memoryResultToJson(result: MemoryResult): JSONObject {
        return JSONObject()
            .put("category", result.category)
            .put("kernelId", result.kernelId)
            .put("kernel", result.kernel)
            .put("arrayBytes", result.arrayBytes)
            .put("totalWorkingSetBytes", result.totalWorkingSetBytes)
            .put("throughputBytesPerSec", result.throughputBytesPerSec)
            .put("logicalBytes", result.logicalBytes)
            .put("elapsedSeconds", result.elapsedSeconds)
            .put("mode", result.mode)
            .put("cpuId", result.cpuId ?: JSONObject.NULL)
            .put("threadsUsed", result.threadsUsed)
            .put("affinityApplied", result.affinityApplied)
            .put("executionCpu", result.executionCpu)
            .put("executionCpus", JSONArray(result.executionCpus))
            .put("executionCpusEnd", JSONArray(result.executionCpusEnd))
            .put("expectedCpus", JSONArray(result.expectedCpus))
            .put("latencyNs", result.latencyNs ?: JSONObject.NULL)
            .put("perThreadArrays", result.perThreadArrays)
    }

    private fun parseMemoryResult(item: JSONObject): MemoryResult {
        val cpuId = if (item.isNull("cpuId")) null else item.optInt("cpuId", -1).takeIf { it >= 0 }
        val array = item.optJSONArray("executionCpus") ?: JSONArray()
        val observed = (0 until array.length()).mapNotNull { array.optInt(it, -1).takeIf { id -> id >= 0 } }
        return MemoryResult(
            category = item.optString("category", "STREAM"),
            kernelId = item.optInt("kernelId", -1),
            kernel = item.optString("kernel", "Unknown"),
            arrayBytes = item.optLong("arrayBytes", 0L),
            totalWorkingSetBytes = item.optLong("totalWorkingSetBytes", 0L),
            throughputBytesPerSec = item.optDouble("throughputBytesPerSec", 0.0),
            logicalBytes = item.optLong("logicalBytes", 0L),
            elapsedSeconds = item.optDouble("elapsedSeconds", 0.0),
            mode = item.optString("mode", "UNKNOWN"),
            cpuId = cpuId,
            threadsUsed = item.optInt("threadsUsed", 1).coerceAtLeast(1),
            affinityApplied = item.optBoolean("affinityApplied", false),
            executionCpu = item.optInt("executionCpu", -1),
            executionCpus = observed,
            executionCpusEnd = (0 until (item.optJSONArray("executionCpusEnd") ?: JSONArray()).length())
                .mapNotNull { i -> item.optJSONArray("executionCpusEnd")?.optInt(i, -1)?.takeIf { it >= 0 } },
            expectedCpus = (0 until (item.optJSONArray("expectedCpus") ?: JSONArray()).length())
                .mapNotNull { i -> item.optJSONArray("expectedCpus")?.optInt(i, -1)?.takeIf { it >= 0 } },
            latencyNs = if (item.isNull("latencyNs")) null else
                item.optDouble("latencyNs", Double.NaN).takeIf { it.isFinite() && it > 0.0 },
            perThreadArrays = item.optBoolean("perThreadArrays", false)
        )
    }

    private fun formatBytes(bytes: Long): String {
        val kib = 1024.0
        val mib = kib * 1024.0
        // One decimal for small non-integral values (1.5 MiB, 6 KiB stays 6);
        // 0.9.0 rounded 1.5 MiB to "2 MiB".
        fun scaled(value: Double, unit: String): String =
            if (value < 10.0 && kotlin.math.abs(value - Math.rint(value)) > 1e-9)
                String.format(Locale.US, "%.1f %s", value, unit)
            else String.format(Locale.US, "%.0f %s", value, unit)
        return when {
            bytes >= mib -> scaled(bytes / mib, "MiB")
            bytes >= kib -> scaled(bytes / kib, "KiB")
            else -> "$bytes B"
        }
    }

    private fun showMemoryResults(results: List<MemoryResult>, savedRun: JSONObject? = null) {
        running = false
        baseLayout("Memory benchmark results")
        addText("Independent memory measurements · not included in CPU scores", 13f)

        val cache = results.filter { it.category == "CACHE" }
        if (cache.isNotEmpty()) {
            addText("CACHE WORKING-SET SWEEP", 18f)
            cache.forEach { addMemoryResult(it) }
        }
        val stream = results.filter { it.category == "STREAM" }
        if (stream.isNotEmpty()) {
            addText("LARGE-ARRAY STREAMING", 18f)
            stream.forEach { addMemoryResult(it) }
        }
        addLatencySection(results.filter { it.category == "LATENCY" }, savedRun?.optBoolean("latencySweepTruncated", false) == true)
        addText(
            "Bandwidth is logical data read + written by the test kernel, expressed in decimal GB/s. " +
                "Cache sweep sizes are the working set per core (three TRIAD arrays). " +
                "Large-array streaming is DRAM-oriented; cache residency and physical bus traffic are not directly measured.",
            11f,
            null
        )
        memoryResultFile(results)?.let { file -> addResultActions(file) }
        addAction("MEMORY HOME") { buildHome(HomeSection.MEMORY) }
        addAction("BENCHMARK HISTORY") { showHistory() }
    }

    private fun addMemoryResult(result: MemoryResult) {
        val gbps = result.throughputBytesPerSec / 1_000_000_000.0
        val title = when {
            result.category == "CACHE" && result.perThreadArrays ->
                "${formatBytes(result.arrayBytes * 3L)} per core · TRIAD (3 × ${formatBytes(result.arrayBytes)})"
            result.category == "CACHE" -> "${formatBytes(result.arrayBytes)} per array · TRIAD"
            else -> "${result.kernel} · ${formatBytes(result.arrayBytes)} per array"
        }
        addText("$title   ${String.format(Locale.US, "%.0f", gbps)} GB/s", 15f)
        addText("Working set ${formatBytes(result.totalWorkingSetBytes)}", 12f)
        if (!result.valid) addText("This measurement could not be validated and is excluded from comparisons.", 12f, warning = true)
    }

    private fun addLatencySection(latency: List<MemoryResult>, truncated: Boolean) {
        if (latency.isEmpty()) return
        val cpu = latency.firstOrNull()?.cpuId
        addText("MEMORY LATENCY · POINTER CHASE" + (cpu?.let { " · CPU $it" } ?: ""), 18f)
        latency.forEach { result ->
            val ns = result.latencyNs
            val value = if (ns == null) "—" else if (ns < 10.0) String.format(Locale.US, "%.2f ns", ns)
                else String.format(Locale.US, "%.1f ns", ns)
            addText("${formatBytes(result.arrayBytes)}   $value", 15f)
            if (!result.valid) addText("This measurement could not be validated and is excluded from comparisons.", 12f, warning = true)
        }
        addText(
            "One dependent load per 64-byte line in a single random cycle, so prefetchers cannot help. " +
                "Large sizes include TLB misses, as in other full-random latency tests.",
            11f
        )
        if (truncated) addText("The largest sizes were skipped because the device could not allocate them.", 12f, warning = true)
    }

    private fun makeRunRecord(
        suite: String,
        startedAtWall: Long,
        durationMs: Long,
        threadCount: Int,
        selected: List<Int>
    ): JSONObject {
        return JSONObject()
            .put("runId", UUID.randomUUID().toString())
            .put("suite", suite)
            .put("date", startedAtWall)
            .put("completedAt", System.currentTimeMillis())
            .put("durationMs", durationMs)
            .put("version", currentAppVersion())
            .put("baselineVersion", Baseline.VERSION)
            .put("device", "${Build.MANUFACTURER} ${Build.MODEL}".trim())
            .put("manufacturer", Build.MANUFACTURER)
            .put("model", Build.MODEL)
            .put("hardware", Build.HARDWARE)
            .put("socModel", currentSocModel())
            .put("socManufacturer", currentSocManufacturer())
            .put("board", Build.BOARD)
            .put("deviceCode", Build.DEVICE)
            .put("androidRelease", Build.VERSION.RELEASE)
            .put("sdkInt", Build.VERSION.SDK_INT)
            .put("abis", JSONArray(Build.SUPPORTED_ABIS.toList()))
            .put("threadCount", threadCount)
            .put("selectedCpus", JSONArray(selected))
    }

    private fun appendHistory(run: JSONObject) {
        val preferences = getSharedPreferences("history", MODE_PRIVATE)
        val old = try { JSONArray(preferences.getString("runs", "[]")) } catch (_: Exception) { JSONArray() }
        val next = JSONArray().put(run)
        var kept = 0
        for (i in 0 until old.length()) {
            if (kept >= 49) break
            val oldRun = old.optJSONObject(i) ?: continue
            next.put(oldRun)
            kept++
        }
        preferences.edit().putString("runs", next.toString()).apply()
    }

    @Suppress("DEPRECATION")
    private fun currentAppVersion(): String {
        return try {
            packageManager.getPackageInfo(packageName, 0).versionName ?: "0.9.7"
        } catch (_: Exception) {
            "0.9.7"
        }
    }

    private fun currentSocManufacturer(): String {
        return try { if (Build.VERSION.SDK_INT >= 31) Build.SOC_MANUFACTURER.orEmpty() else "" }
        catch (_: Exception) { "" }
    }

    private fun currentSocModel(): String {
        return try { if (Build.VERSION.SDK_INT >= 31) Build.SOC_MODEL.orEmpty() else "" }
        catch (_: Exception) { "" }
    }

    private fun loadHistory(): JSONArray {
        return try {
            JSONArray(getSharedPreferences("history", MODE_PRIVATE).getString("runs", "[]"))
        } catch (_: Exception) {
            JSONArray()
        }
    }

    private fun formatDate(timestamp: Long): String =
        SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.getDefault()).format(Date(timestamp))

    private fun formatDuration(durationMs: Long): String {
        val totalSeconds = durationMs.coerceAtLeast(0L) / 1000L
        val minutes = totalSeconds / 60L
        val seconds = totalSeconds % 60L
        return if (minutes > 0) "${minutes}m ${seconds}s" else "${seconds}s"
    }

    private fun showHistory() {
        baseLayout("Benchmark history")
        val runs = loadHistory()
        if (runs.length() == 0) {
            addText("No benchmark runs yet. Your completed results will appear here.", 14f)
            addAction("Back", primary = true) { buildHome(homeSection) }
            return
        }
        addText("Saved benchmark runs", 18f)
        for (i in 0 until runs.length()) {
            val run = runs.optJSONObject(i) ?: continue
            val suite = run.optString("suite", "LEGACY")
            val benchmarkType = run.optString("benchmarkType")
            val title = when {
                benchmarkType == "SCORE_BUILDER" -> "Score Builder"
                suite == "CPU" && benchmarkType == "DEVELOPER_OVERRIDE" -> "Single-core override"
                suite == "CPU" -> "CPU benchmark"
                suite == "MEMORY" -> "Memory benchmark"
                else -> "Legacy benchmark"
            }
            val date = formatDate(run.optLong("date", 0L))
            val device = run.optString("device", "Unknown device")
            val detailText = when (suite) {
                "CPU" -> {
                    val array = run.optJSONArray("results") ?: JSONArray()
                    val parsed = (0 until array.length()).mapNotNull { array.optJSONObject(it)?.let(::parseCpuResult) }
                    val multi = cpuScore(parsed.filter { it.mode == "MULTI" })
                    val single = cpuScore(parsed.filter { it.mode == "SINGLE" })
                    listOfNotNull(
                        single?.let { "SC ${formatScore(it)}" },
                        multi?.let { "MC ${formatScore(it)}" }
                    ).joinToString("  ·  ").ifBlank { "${array.length()} workload results" }
                }
                "MEMORY" -> {
                    val array = run.optJSONArray("memoryResults") ?: JSONArray()
                    "${array.length()} memory measurements"
                }
                else -> "Historical result"
            }
            addHistoryEntry(title, "$date  ·  $device", detailText) { showHistoryDetails(run) }
        }
        addAction("Clear all history") {
            addConfirmationDialog(
                "Clear benchmark history?",
                "This permanently deletes all saved CPU and memory benchmark runs from this device.",
                "Cancel", "Delete all"
            ) {
                getSharedPreferences("history", MODE_PRIVATE).edit().putString("runs", "[]").apply()
                showHistory()
            }
        }
        addAction("Back", primary = true) { buildHome(homeSection) }
    }

    private fun addHistoryMetadata(run: JSONObject) {
        addText(formatDate(run.optLong("date", 0L)), 16f)
        addInfoLine("Device", run.optString("device", "Unknown"))
        val soc = run.optString("socModel").ifBlank {
            run.optString("hardware").ifBlank { run.optString("soc", "Unknown") }
        }
        val manufacturer = run.optString("socManufacturer")
        addInfoLine("Processor", if (manufacturer.isNotBlank()) "$manufacturer $soc" else soc)
        addInfoLine("Android", "${run.optString("androidRelease", "Not recorded")} · API ${run.optInt("sdkInt", 0).takeIf { it > 0 } ?: "?"}")
        addInfoLine("App version", run.optString("version", "Unknown"))
        addInfoLine("Duration", formatDuration(run.optLong("durationMs", 0L)))
    }

    private fun showHistoryDetails(run: JSONObject, initialTab: Int = 0) {
        val suite = run.optString("suite", "LEGACY")
        baseLayout(when (suite) {
            "CPU" -> when (run.optString("benchmarkType")) {
                "DEVELOPER_OVERRIDE" -> "Developer override details"
                "SCORE_BUILDER" -> "Optimized Score Builder results"
                else -> "CPU run details"
            }
            "MEMORY" -> "Memory run details"
            else -> "Legacy run details"
        })
        addHistoryMetadata(run)
        when (suite) {
            "CPU" -> {
                val array = run.optJSONArray("results") ?: JSONArray()
                val results = (0 until array.length()).mapNotNull { array.optJSONObject(it)?.let { obj -> parseCpuResult(obj) } }
                val historyOverride = run.optString("benchmarkType") == "DEVELOPER_OVERRIDE"
                val historyScoreBuilder = run.optString("benchmarkType") == "SCORE_BUILDER"
                if (historyOverride || historyScoreBuilder) {
                    renderCpuHistoryResults(results, historyOverride, historyScoreBuilder)
                } else {
                    screenElements += leaderboardResultsElement(
                        cpuResultsElement(results), results,
                        ownName = "This run",
                        ownSubtitle = run.optString("device", "").ifBlank { formatDate(run.optLong("date", 0L)) },
                        initialTab = initialTab
                    ) { tab -> showHistoryDetails(run, tab) }
                }
            }
            "MEMORY" -> {
                val array = run.optJSONArray("memoryResults") ?: JSONArray()
                val results = (0 until array.length()).mapNotNull { array.optJSONObject(it)?.let { obj -> parseMemoryResult(obj) } }
                val cache = results.filter { it.category == "CACHE" }
                val stream = results.filter { it.category == "STREAM" }
                if (cache.isNotEmpty()) {
                    addText("CACHE WORKING-SET SWEEP", 17f)
                    cache.forEach { addMemoryResult(it) }
                }
                if (stream.isNotEmpty()) {
                    addText("LARGE-ARRAY STREAMING", 17f)
                    stream.forEach { addMemoryResult(it) }
                }
                addLatencySection(results.filter { it.category == "LATENCY" }, run.optBoolean("latencySweepTruncated", false))
                if (results.any { !it.valid }) {
                    addText("One or more memory measurements could not be validated and are excluded from comparisons.", 12f, warning = true)
                }
            }
            else -> renderLegacyHistory(run)
        }

        addAction("Delete this run") {
            addConfirmationDialog(
                "Delete this benchmark run?",
                "Only this saved run will be removed.",
                "Cancel", "Delete"
            ) { deleteHistoryRun(run) }
        }
        addAction("BACK TO HISTORY") { showHistory() }
    }

    private fun renderCpuHistoryResults(
        results: List<CpuResult>,
        isDeveloperOverride: Boolean = false,
        isScoreBuilder: Boolean = false
    ) {
        screenElements += cpuResultsElement(results, isDeveloperOverride, isScoreBuilder)
    }

    private fun renderLegacyHistory(run: JSONObject) {
        addText(
            "Legacy 0.2.x run. Memory bandwidth was mixed into the old CPU suite and the results were not calibrated. This record is preserved for historical reference and is excluded from TB-2 scoring.",
            12f,
            warning = true
        )
        val array = run.optJSONArray("results") ?: JSONArray()
        for (i in 0 until array.length()) {
            val item = array.optJSONObject(i) ?: continue
            val name = item.optString("name", "Unknown")
            val throughput = item.optDouble("throughput", 0.0)
            val isMemory = name.equals("Memory bandwidth", true)
            val value = if (isMemory) throughput / (1024.0 * 1024.0) else throughput / 1_000_000.0
            val unit = if (isMemory) "MiB/s · legacy" else "M units/s · legacy"
            addText("$name: ${String.format(Locale.US, "%.0f", value)} $unit", 12f)
        }
    }

    private fun deleteHistoryRun(target: JSONObject) {
        val preferences = getSharedPreferences("history", MODE_PRIVATE)
        val current = loadHistory()
        val targetId = target.optString("runId")
        val targetJson = target.toString()
        val next = JSONArray()
        var removed = false
        for (i in 0 until current.length()) {
            val candidate = current.optJSONObject(i) ?: continue
            val matches = if (targetId.isNotBlank()) {
                candidate.optString("runId") == targetId
            } else {
                candidate.toString() == targetJson
            }
            if (matches && !removed) removed = true else next.put(candidate)
        }
        preferences.edit().putString("runs", next.toString()).apply()
        showHistory()
        if (!removed) {
            Toast.makeText(this, "That history entry was not found; history was refreshed.", Toast.LENGTH_SHORT).show()
        }
    }

    override fun onDestroy() {
        startupGeneration++
        super.onDestroy()
        executor.shutdownNow()
    }
}
