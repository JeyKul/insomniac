package dev.nightshot.throughputbench

object BenchmarkNative {
    const val GPU_API_VULKAN = 0
    const val GPU_API_OPENGL = 1
    /** OpenGL ES 3.0: no compute shaders, five tests, its own score version. */
    const val GPU_API_GL3 = 2

    init { System.loadLibrary("throughputbench") }

    external fun getCpuInfo(): String
    external fun getMemoryInfo(): String
    external fun runWorkload(workload: Int, threads: Int, warmupMs: Int, durationMs: Int, targetCpu: Int): String
    external fun beginSingleCoreSuite()
    external fun runSingleCoreSuite(targetCpu: Int, warmupMs: Int, durationMs: Int, interTestCooldownMs: Int): String
    external fun getSingleCoreSuiteProgress(): Int
    external fun cancelSingleCoreSuite()
    external fun profileCore(cpu: Int, warmupMs: Int, sampleMs: Int, repetitions: Int): String
    external fun profileAllPossibleCores(
        warmupMs: Int,
        sampleMs: Int,
        repetitions: Int,
        activationMs: Int
    ): String

    /**
     * STREAM-style memory kernel. [perThreadArrays] = true gives every worker a
     * private set of three arrays of [arrayBytes] each (cache sweep: same
     * per-core footprint in single- and multi-core runs); false splits one set
     * of arrays between the workers (large-array bandwidth).
     */
    external fun runMemoryWorkload(
        kernel: Int,
        threads: Int,
        durationMs: Int,
        targetCpu: Int,
        arrayBytes: Long,
        perThreadArrays: Boolean
    ): String

    /** Graphics API for every GPU call: [GPU_API_VULKAN] or [GPU_API_OPENGL] (OpenGL ES 3.1). */
    external fun setGpuApi(api: Int)
    external fun getGpuApi(): Int
    /** Score version of GPU results on the selected API (GPU-0.2, GPU-0.2-GL3). */
    external fun getGpuScoreVersion(): String
    external fun getGpuInfo(): String
    external fun getGpuProgress(): Int
    external fun cancelGpu()

    /** surface == null: offscreen, scored. A Surface: Watch mode, presents to it. */
    external fun runGpuScene(width: Int, height: Int, warmupMs: Int, durationMs: Int, surface: android.view.Surface?): String
    external fun runGpuTest(test: Int, warmupMs: Int, durationMs: Int): String
    external fun getGpuTestCount(): Int
    external fun getGpuTestName(test: Int): String
    external fun getGpuTestUnit(test: Int): String
    external fun gpuScore(test: Int, throughput: Double): Double
    /** Result-file proof: fixed-iteration workload checksums for [seed] (see insomniac.h). */
    external fun resultProof(seed: String): String

    /** The "system" object for result files (CPU, topology, caches, RAM, board, features). */
    external fun systemDetails(board: String, firmware: String): String

    /** Dependent random pointer-chase latency over [bytes] on [targetCpu]. */
    external fun runLatencyPoint(targetCpu: Int, bytes: Long): String
}
