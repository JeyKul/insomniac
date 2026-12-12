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
}
