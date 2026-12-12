package dev.nightshot.throughputbench

import android.content.Context
import kotlin.math.exp
import kotlin.math.ln

/**
 * Insomniac 0.8.1 calibration for the Nokia 8 (Qualcomm Snapdragon 835).
 *
 * The reference throughputs below are the user-provided 0.8.0 aggregate
 * measurements from three runs, using the rounded values displayed by the
 * application. Multi-Core throughput is the denominator for each workload.
 * Each individual score is 800 * measured throughput / its Multi-Core
 * reference throughput. The aggregate is the geometric mean of all ten
 * individual workload scores.
 *
 * Consequently, the Nokia 8 Multi-Core reference aggregate is 800 points.
 * The corresponding Single-Core aggregate is approximately 203.85 points
 * (displayed as 204), derived from its measured per-workload throughput.
 */
object Baseline {
    const val VERSION = "TB-8.1-NOKIA8-SD835"

    private const val MULTI_CORE_REFERENCE_SCORE = 800.0

    // Throughput units match BenchmarkNative's raw output (bytes/s where the
    // UI displays MB/s or MPix/s, and native units/s for route planning).
    private val referenceThroughput = mapOf(
        0 to 226_000_000.0,  // Video encoding: 226 MPix/s
        1 to 15_731.0,       // Min-cost route planning: 15,731 solves/s
        2 to 167_000_000.0,  // AES-256 CTR: 167 MB/s
        3 to 34_000_000.0,   // Ray tracing: 34 MPix/s
        4 to 435_000_000.0,  // Molecular dynamics: 435 M pair interactions/s
        5 to 20_800_000.0,   // FP32 lattice fluid: 20.80 M updates/s
        6 to 63_040_000.0,   // Tensor-field evolution: 63.04 M updates/s
        7 to 45_550_000.0,   // Finite-element solver: 45.55 M iterations/s
        8 to 13_350_000.0,   // Discrete-event network: 13.35 M events/s
        9 to 142_550_000.0   // High-compression pipeline: 142.55 MB/s input
    )

    fun reference(@Suppress("UNUSED_PARAMETER") context: Context): Map<Int, Double> =
        referenceThroughput

    fun hasReference(@Suppress("UNUSED_PARAMETER") context: Context): Boolean =
        referenceThroughput.size == 10

    fun score(
        @Suppress("UNUSED_PARAMETER") context: Context,
        workloadId: Int,
        throughput: Double
    ): Double? {
        val reference = referenceThroughput[workloadId] ?: return null
        if (!throughput.isFinite() || throughput <= 0.0 || reference <= 0.0) return null
        val result = MULTI_CORE_REFERENCE_SCORE * (throughput / reference)
        return result.takeIf { it.isFinite() && it > 0.0 }
    }

    fun geometricMean(scores: List<Double>): Double? {
        if (scores.isEmpty() || scores.any { !it.isFinite() || it <= 0.0 }) return null
        val result = exp(scores.sumOf { ln(it) } / scores.size)
        return result.takeIf { it.isFinite() && it > 0.0 }
    }
}
