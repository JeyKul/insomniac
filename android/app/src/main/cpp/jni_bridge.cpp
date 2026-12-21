// JNI bindings for dev.nightshot.throughputbench.BenchmarkNative. All logic
// lives in the shared engine (core/); this file only marshals strings.
#include <jni.h>
#include "insomniac/insomniac.h"

namespace {
jstring take(JNIEnv* env, char* json) {
    jstring result = env->NewStringUTF(json ? json : "{}");
    ins_free(json);
    return result;
}
} // namespace

#define INS_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_dev_nightshot_throughputbench_BenchmarkNative_##name

INS_JNI(jstring, getCpuInfo)(JNIEnv* env, jobject) { return take(env, ins_get_cpu_info()); }
INS_JNI(jstring, getMemoryInfo)(JNIEnv* env, jobject) { return take(env, ins_get_memory_info()); }

INS_JNI(jstring, runWorkload)(JNIEnv* env, jobject, jint workload, jint threads, jint warmupMs,
                             jint durationMs, jint targetCpu) {
    return take(env, ins_run_workload(workload, threads, warmupMs, durationMs, targetCpu));
}

INS_JNI(void, beginSingleCoreSuite)(JNIEnv*, jobject) { ins_begin_single_core_suite(); }
INS_JNI(jint, getSingleCoreSuiteProgress)(JNIEnv*, jobject) { return ins_get_single_core_suite_progress(); }
INS_JNI(void, cancelSingleCoreSuite)(JNIEnv*, jobject) { ins_cancel_single_core_suite(); }

INS_JNI(jstring, runSingleCoreSuite)(JNIEnv* env, jobject, jint targetCpu, jint warmupMs, jint durationMs,
                                    jint interTestCooldownMs) {
    return take(env, ins_run_single_core_suite(targetCpu, warmupMs, durationMs, interTestCooldownMs));
}

INS_JNI(jstring, profileCore)(JNIEnv* env, jobject, jint cpu, jint warmupMs, jint sampleMs, jint repetitions) {
    return take(env, ins_profile_core(cpu, warmupMs, sampleMs, repetitions));
}

INS_JNI(jstring, profileAllPossibleCores)(JNIEnv* env, jobject, jint warmupMs, jint sampleMs, jint repetitions,
                                         jint activationMs) {
    return take(env, ins_profile_all_possible_cores(warmupMs, sampleMs, repetitions, activationMs));
}

INS_JNI(jstring, runMemoryWorkload)(JNIEnv* env, jobject, jint kernel, jint threads, jint durationMs,
                                   jint targetCpu, jlong arrayBytes, jboolean perThreadArrays) {
    return take(env, ins_run_memory_workload(kernel, threads, durationMs, targetCpu, arrayBytes,
                                             perThreadArrays == JNI_TRUE ? 1 : 0));
}

INS_JNI(jstring, runLatencyPoint)(JNIEnv* env, jobject, jint targetCpu, jlong bytes) {
    return take(env, ins_run_latency_point(targetCpu, bytes));
}
