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
#define INS_SCORE_VERSION "TB-8.1-NOKIA8-SD835"
/* Each workload is normalized to this many points at reference throughput. */
#define INS_REFERENCE_POINTS 800.0

const char* ins_engine_version(void);
const char* ins_platform(void);          /* "android", "linux", "windows", "macos", "ios" */
int ins_affinity_supported(void);        /* 1 if threads can be hard-pinned to a CPU */

const char* ins_workload_name(int workload);
const char* ins_workload_unit(int workload);
/* Nokia 8 (Snapdragon 835) multi-core reference throughput for this workload. */
double ins_reference_throughput(int workload);
/* 800 * throughput / reference, or 0 if not computable. */
double ins_score(int workload, double throughput);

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

char* ins_run_memory_workload(int kernel, int threads, int durationMs, int targetCpu, long long arrayBytes);

void ins_free(char* json);

#ifdef __cplusplus
}
#endif
#endif
