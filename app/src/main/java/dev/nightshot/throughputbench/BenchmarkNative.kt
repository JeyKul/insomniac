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

    /** Dependent random pointer-chase latency over [bytes] on [targetCpu]. */
    external fun runLatencyPoint(targetCpu: Int, bytes: Long): String
}
