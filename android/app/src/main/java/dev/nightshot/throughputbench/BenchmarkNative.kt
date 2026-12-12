package dev.nightshot.throughputbench

object BenchmarkNative {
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

    external fun runMemoryWorkload(
        kernel: Int,
        threads: Int,
        durationMs: Int,
        targetCpu: Int,
        arrayBytes: Long
    ): String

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
}
