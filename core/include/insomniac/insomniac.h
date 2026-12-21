/* Insomniac benchmark engine: C API shared by every front end
 * (Android JNI, iOS Swift, desktop CLI). Every string result is a
 * heap-allocated JSON document; release it with ins_free(). */
#ifndef INSOMNIAC_H
#define INSOMNIAC_H

#ifdef __cplusplus
extern "C" {
#endif

#define INS_WORKLOAD_COUNT 10
/* Scoring generation. Bump when workloads, timing rules or references change. */
#define INS_SCORE_VERSION "TB-9.5-NOKIA8-SD835"  /* stored in results; never shown */
/* What front ends show for the scoring scale. */
#define INS_SCORE_NAME "TB-9.5"
/* Each workload is normalized to this many points at reference throughput. */
#define INS_REFERENCE_POINTS 800.0

/* Sections of the overall score (0.9.5b): weighted geometric mean of the
 * per-section geometric means. */
#define INS_SECTION_INTEGER 0  /* video, route planning, network, compression: 48% */
#define INS_SECTION_FLOAT 1    /* ray tracing, MD, LBM, tensor, FEM: 48% */
#define INS_SECTION_CRYPTO 2   /* AES-256 CTR: 4% */
#define INS_SECTION_COUNT 3

const char* ins_engine_version(void);
const char* ins_platform(void);          /* "android", "linux", "windows", "macos", "ios" */
int ins_affinity_supported(void);        /* 1 if threads can be hard-pinned to a CPU */

const char* ins_workload_name(int workload);
const char* ins_workload_unit(int workload);
/* Reference throughput for this workload (= 800 points on the TB-9.5 scale). */
double ins_reference_throughput(int workload);
/* 800 * throughput / reference, or 0 if not computable. */
double ins_score(int workload, double throughput);
int ins_workload_section(int workload);  /* INS_SECTION_*, or -1 */
double ins_section_weight(int section);
/* Overall score from INS_WORKLOAD_COUNT workload scores (index = workload id).
 * Returns 0 if any score is missing or not positive. */
double ins_aggregate_score(const double* scores);

char* ins_get_cpu_info(void);
char* ins_get_memory_info(void);

/* targetCpu < 0: multi-core (one worker per available CPU; threads is ignored).
 * targetCpu >= 0: single worker on that CPU (best effort where pinning is unsupported). */
char* ins_run_workload(int workload, int threads, int warmupMs, int durationMs, int targetCpu);

void ins_begin_single_core_suite(void);
int ins_get_single_core_suite_progress(void);  /* 0..10000 */
void ins_cancel_single_core_suite(void);
char* ins_run_single_core_suite(int targetCpu, int warmupMs, int durationMs, int interTestCooldownMs);

char* ins_profile_core(int cpu, int warmupMs, int sampleMs, int repetitions);
char* ins_profile_all_possible_cores(int warmupMs, int sampleMs, int repetitions, int activationMs);

/* STREAM-style kernel (0 COPY, 1 SCALE, 2 ADD, 3 TRIAD). perThreadArrays != 0
 * gives every worker its own three arrays of arrayBytes (cache sweep: same
 * per-core footprint in single- and multi-core runs); 0 splits one set of
 * arrays between the workers (large-array bandwidth). */
char* ins_run_memory_workload(int kernel, int threads, int durationMs, int targetCpu, long long arrayBytes,
                              int perThreadArrays);
/* Dependent random pointer-chase latency over `bytes` on one CPU
 * (targetCpu < 0: wherever the scheduler places it). */
char* ins_run_latency_point(int targetCpu, long long bytes);

/* Result proof: runs every workload for a fixed number of iterations on a
 * dataset derived from `seed` (any string, e.g. a result's payload hash) and
 * returns the output checksums: {"proofVersion":1,"seed":..,"workloads":
 * [{"id":0,"iterations":n,"digest":"<16 hex>"},..],"ms":..}. Same seed, same
 * digests on every platform for the integer and crypto workloads
 * (INS_PROOF_PORTABLE_MASK); floating-point digests can differ between
 * CPU architectures (FMA contraction). */
#define INS_PROOF_VERSION 1
/* Workloads whose proof digests are bit-identical on x86-64 and arm64
 * (integer and crypto: video, route planning, AES, network, compression). */
#define INS_PROOF_PORTABLE_MASK 0x307
char* ins_result_proof(const char* seed);

void ins_free(char* json);

#ifdef __cplusplus
}
#endif
#endif
