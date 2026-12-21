package dev.nightshot.throughputbench

import android.content.Context
import kotlin.math.exp
import kotlin.math.ln

/**
 * Insomniac 0.9.5 calibration for the Nokia 8 (Qualcomm Snapdragon 835).
 *
 * Re-based on the user's Nokia 8 run with 0.9.3b (engine TB-9.3: hardware AES,
 * bundled zlib, batched network clock, allocation-free route planner). Each
 * reference below is that run's Multi-Core throughput for the workload, so
 * the Nokia 8 scores exactly 800 on every Multi-Core workload and 800 overall.
 * Its Single-Core aggregate computes to about 192 with the 0.9.5b section
 * weights (194 with ten equal weights).
 *
 * The references were derived from the run's displayed scores against the
 * 0.8.1 references (throughput = score / 800 x old reference), which keeps
 * more precision than the rounded throughput labels.
 *
 * Workload formula unchanged: score = 800 x throughput / reference. The
 * overall aggregate is a weighted geometric mean (see weightedAggregate). Scores saved by older versions
 * keep the value stored with them (TB-8.1 scale) and are not comparable.
 */
object Baseline {
    const val VERSION = "TB-9.5-NOKIA8-SD835"

    private const val MULTI_CORE_REFERENCE_SCORE = 800.0

    // Throughput units match BenchmarkNative's raw output (bytes/s where the
    // UI displays MB/s or MPix/s, and native units/s for route planning).
    private val referenceThroughput = mapOf(
        0 to 227_977_500.0,     // Video encoding: 228.0 MPix/s
        1 to 17_796.0,          // Min-cost route planning: 17,796 solves/s
        2 to 10_572_978_750.0,  // AES-256 CTR: 10,573 MB/s (ARMv8 Crypto Extensions)
        3 to 34_170_000.0,      // Ray tracing: 34.17 MPix/s
        4 to 447_506_250.0,     // Molecular dynamics: 447.5 M pair interactions/s
        5 to 21_294_000.0,      // FP32 lattice fluid: 21.29 M updates/s
        6 to 61_306_400.0,      // Tensor-field evolution: 61.31 M updates/s
        7 to 45_436_125.0,      // Finite-element solver: 45.44 M iterations/s
        8 to 22_678_312.0,      // Discrete-event network: 22.68 M events/s
        9 to 147_895_625.0      // High-compression pipeline: 147.9 MB/s input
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

    /**
     * Overall CPU score (0.9.5b, TB-9.5 baseline): weighted geometric mean of
     * three section scores, each the plain geometric mean of its workloads.
     *
     *   Integer 48%: video encoding (0), route planning (1), network (8),
     *                compression (9). The video kernel is integer SAD motion
     *                search plus integer quantisation, and SPEC CPU2017 also
     *                files x264 under SPECrate Integer.
     *   Floating point 48%: ray tracing (3), molecular dynamics (4), LBM (5),
     *                tensor (6), FEM (7).
     *   Crypto 4%:   AES-256 CTR (2).
     *
     * Integer and FP count equally because both are halves of raw throughput.
     * Crypto is one narrow kernel that a dedicated unit accelerates 30-60x;
     * at 4% a CPU without AES instructions (about 40x slower AES) loses about
     * 14% of its overall score instead of about 31% with ten equal weights.
     * A geometric mean keeps the ranking of two devices independent of the
     * reference device. Category lanes on screen stay unweighted.
     */
    val INTEGER_WORKLOADS = listOf(0, 1, 8, 9)
    val FLOAT_WORKLOADS = listOf(3, 4, 5, 6, 7)
    val CRYPTO_WORKLOADS = listOf(2)
    const val INTEGER_WEIGHT = 0.48
    const val FLOAT_WEIGHT = 0.48
    const val CRYPTO_WEIGHT = 0.04

    fun weightedAggregate(scoresById: Map<Int, Double>): Double? {
        val integer = geometricMean(INTEGER_WORKLOADS.map { scoresById[it] ?: return null }) ?: return null
        val float = geometricMean(FLOAT_WORKLOADS.map { scoresById[it] ?: return null }) ?: return null
        val crypto = geometricMean(CRYPTO_WORKLOADS.map { scoresById[it] ?: return null }) ?: return null
        val result = exp(INTEGER_WEIGHT * ln(integer) + FLOAT_WEIGHT * ln(float) + CRYPTO_WEIGHT * ln(crypto))
        return result.takeIf { it.isFinite() && it > 0.0 }
    }

    fun geometricMean(scores: List<Double>): Double? {
        if (scores.isEmpty() || scores.any { !it.isFinite() || it <= 0.0 }) return null
        val result = exp(scores.sumOf { ln(it) } / scores.size)
        return result.takeIf { it.isFinite() && it > 0.0 }
    }
}
